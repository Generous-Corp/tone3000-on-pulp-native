#include "src/CabinetStage.hpp"
#include "src/CatalogRefreshPolicy.hpp"
#include "src/Catalog.hpp"
#include "src/PresetFolder.hpp"
#include "src/Processor.hpp"
#include "src/GpuStatusText.hpp"
#include "A2Fixture.hpp"
#if T3K_HAS_A2_PROVIDER_API
#include "A2UncalibratedFixture.hpp"
#endif

#include <pulp/state/properties_file.hpp>
#include <pulp/format/headless.hpp>
#include <pulp/gpu_audio/gpu_audio_availability.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <mutex>
#include <numbers>
#include <new>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#if defined(__APPLE__)
#include <mach/mach.h>
#include <mach/task_info.h>
#endif
#if defined(_WIN32)
#include <malloc.h>
#endif

// This executable is a test host. Count every C++ allocation made directly
// by its callback, including aligned model buffers, without instrumenting a
// product target. Allocation on a UI/control thread is deliberately allowed.
namespace {
thread_local bool previewAudioCallback = false;
std::atomic<unsigned> previewAudioAllocations{0};
struct PreviewAudioCallbackScope {
  PreviewAudioCallbackScope() { previewAudioCallback = true; }
  ~PreviewAudioCallbackScope() { previewAudioCallback = false; }
};
}

void* operator new(std::size_t size) {
  if (previewAudioCallback) previewAudioAllocations.fetch_add(1, std::memory_order_relaxed);
  if (void* memory = std::malloc(std::max<std::size_t>(size, 1))) return memory;
  throw std::bad_alloc();
}
void* operator new[](std::size_t size) { return ::operator new(size); }
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
  try { return ::operator new(size); } catch (...) { return nullptr; }
}
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
  try { return ::operator new[](size); } catch (...) { return nullptr; }
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete[](void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }
void operator delete[](void* memory, std::size_t) noexcept { std::free(memory); }
void operator delete(void* memory, const std::nothrow_t&) noexcept { std::free(memory); }
void operator delete[](void* memory, const std::nothrow_t&) noexcept { std::free(memory); }
void* operator new(std::size_t size, std::align_val_t alignment) {
  if (previewAudioCallback) previewAudioAllocations.fetch_add(1, std::memory_order_relaxed);
#if defined(_WIN32)
  if (void* memory = _aligned_malloc(std::max<std::size_t>(size, 1),
                                     static_cast<std::size_t>(alignment))) return memory;
#else
  void* memory = nullptr;
  if (posix_memalign(&memory, static_cast<std::size_t>(alignment), std::max<std::size_t>(size, 1)) == 0)
    return memory;
#endif
  throw std::bad_alloc();
}
void* operator new[](std::size_t size, std::align_val_t alignment) {
  return ::operator new(size, alignment);
}
void* operator new(std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept {
  try { return ::operator new(size, alignment); } catch (...) { return nullptr; }
}
void* operator new[](std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept {
  try { return ::operator new[](size, alignment); } catch (...) { return nullptr; }
}
void operator delete(void* memory, std::align_val_t) noexcept {
#if defined(_WIN32)
  _aligned_free(memory);
#else
  std::free(memory);
#endif
}
void operator delete[](void* memory, std::align_val_t alignment) noexcept {
  ::operator delete(memory, alignment);
}
void operator delete(void* memory, std::size_t, std::align_val_t alignment) noexcept {
  ::operator delete(memory, alignment);
}
void operator delete[](void* memory, std::size_t, std::align_val_t alignment) noexcept {
  ::operator delete(memory, alignment);
}
void operator delete(void* memory, std::align_val_t alignment, const std::nothrow_t&) noexcept {
  ::operator delete(memory, alignment);
}
void operator delete[](void* memory, std::align_val_t alignment, const std::nothrow_t&) noexcept {
  ::operator delete(memory, alignment);
}

#if defined(T3K_CHECK_PLUGIN_FORMATS)
#include <clap/clap.h>
#include <pulp/host/plugin_slot.hpp>
#if defined(T3K_CHECK_AUV2)
#include <AudioToolbox/AudioToolbox.h>
#endif
#if defined(_WIN32)
#include <filesystem>
#include <system_error>
#include <type_traits>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif
#endif

namespace t3k {
struct NamStageTestAccess {
  static std::unique_ptr<GpuNam> delayedA2(std::span<const uint8_t> bytes,
                                            uint32_t leadBlocks, std::size_t selected) {
    return GpuNam::delayedCpu(bytes, leadBlocks, selected, nullptr, false);
  }
  static std::uintptr_t model(const NamStage& stage) noexcept {
    return reinterpret_cast<std::uintptr_t>(stage.model_.get());
  }
  static bool a2MaySubmit(const NamStage& stage) noexcept {
    return stage.gpu_ && stage.gpu_->a2CanSubmit();
  }
  static bool queuedTailClassCorrect() noexcept {
    using Path = GpuNam::Path;
    return !GpuNam::queuedWetTail(Path::Priming, true, false) &&
           !GpuNam::queuedWetTail(Path::Handoff, true, false) &&
           !GpuNam::queuedWetTail(Path::Handoff, true, true) &&
           GpuNam::queuedWetTail(Path::Live, true, false) &&
           GpuNam::queuedWetTail(Path::Warming, true, false) &&
           !GpuNam::queuedWetTail(Path::Warming, true, true) &&
           !GpuNam::queuedWetTail(Path::Transition, true, true) &&
           !GpuNam::queuedWetTail(Path::Protected, true, true) &&
           !GpuNam::queuedWetTail(Path::Live, false, false);
  }
  static void prepare(NamStage& stage, std::span<const uint8_t> bytes,
                      GpuNam::ShadowPolicy policy, NamShadowObserver& observer, int maxFrames) {
    stage.prepareImpl(48000, maxFrames, 0.0f, bytes, policy, false, &observer);
  }
  static void prepareWithIdentity(NamStage& stage, std::span<const uint8_t> gpuModel,
                                  double hostRate, int maxFrames, GpuHostIdentity identity) {
    stage.prepareImpl(48000, maxFrames, 0.0f, gpuModel, GpuNam::ShadowPolicy::Worker, false, nullptr,
                      hostRate, {}, false, false, -1, nullptr, identity);
  }
  struct ReserveProbe final : nam::DSP {
    explicit ReserveProbe(std::unique_ptr<nam::DSP> dsp)
        : nam::DSP(1, 1, 48000), inner(std::move(dsp)) {}
    void process(NAM_SAMPLE** in, NAM_SAMPLE** out, int count) override {
      ++calls;
      samples += count;
      maxSlice = std::max(maxSlice, static_cast<unsigned>(count));
      inner->process(in, out, count);
      if (injectNonfinite) out[0][0] = std::numeric_limits<NAM_SAMPLE>::quiet_NaN();
    }
    std::unique_ptr<nam::DSP> inner;
    unsigned calls = 0, samples = 0, maxSlice = 0;
    bool injectNonfinite = false;
  };
  static ReserveProbe& observeReserve(NamStage& stage) {
    auto& reserve = stage.gpu_->delay_->reserve;
    reserve = std::make_unique<ReserveProbe>(std::move(reserve));
    return static_cast<ReserveProbe&>(*reserve);
  }
  static void pump(NamStage& stage) noexcept { stage.gpu_->transport_.pump(); }
  static auto shadowStatus(const NamStage& stage) noexcept { return stage.gpu_->status_snapshot(); }
  static constexpr unsigned shadowQueue = GpuNam::capacity;
  static std::uint64_t shadowInputDrops(const NamStage& stage) noexcept { return stage.gpu_->shadow_status().shadow_input_dropped; }
  static unsigned warmBlocks(const NamStage& stage) noexcept { return static_cast<unsigned>(stage.gpu_->warmBlocks_); }
  static bool reserveSelected(const NamStage& stage) noexcept { return stage.gpu_->usingReserve(); }
  static bool warmingBeforeRender(const NamStage& stage) noexcept {
    return stage.gpu_ && stage.gpu_->path_ == GpuNam::Path::Warming;
  }
  static bool reserveOnly(const NamStage& stage) noexcept {
    return stage.gpu_ && stage.gpu_->reserveOnly_ && !stage.gpu_->state_->dsp;
  }
  static bool silentOutput(const NamStage& stage) noexcept {
    return std::all_of(stage.output_.begin(), stage.output_.end(), [](auto x) { return x == 0; });
  }
  static auto dcTail(const Processor& processor) noexcept {
    return std::array{processor.dcDelay_[0], -processor.dcA1_, processor.outputGain_};
  }
  static void injectNonfiniteFadeSeed(NamStage& stage) noexcept {
    stage.gpu_->path_ = GpuNam::Path::Transition;
    stage.gpu_->transitionStart_ = std::numeric_limits<float>::quiet_NaN();
  }
  static bool checkAccessor(NamStage& stage) noexcept {
    // Compile the newer SDK branch even when running against the older SDK.
    struct Counter {
      uint64_t count;
      uint64_t shadow_double_miss_blocks() const noexcept { return count; }
    };
    auto& gpu = *stage.gpu_;
    const bool found = !gpu.missedDelivery(Counter{0}) && gpu.missedDelivery(Counter{1});
    // The real counters only grow. Do not leave a count that they never had.
    gpu.priorDoubleMisses_ = gpu.priorMisses_ = 0;
    return found;
  }
  static void rejectShortView(NamStage& stage, GpuRigProtection& protection) noexcept {
    auto& gpu = *stage.gpu_;
    const auto& history = *gpu.delay_->history;
    const float* input[]{history.inputs[history.write].data()};
    gpu.processQuantum({input, 1, GpuNam::blockSize - 1}, protection, 0.0f);
  }
  static int prewarm(const NamStage& stage) { return stage.model_->GetPrewarmSamples(); }
  static void resetModelHistory(NamStage& stage) { stage.model_->Reset(48000, 128); }
  static void resetReserveHistory(NamStage& stage) { stage.gpu_->delay_->reserve->Reset(48000, 128); }
  static NamStage& stage(Processor& processor, std::size_t index) {
    return std::get<Processor::ModelAsset>(processor.rig_->blocks.at(index).asset)->stage;
  }
  static std::size_t retiredRigs(const Processor& processor) {
    std::lock_guard lock(processor.rigMutex_);
    return processor.retired_.size();
  }
};
} // namespace t3k

namespace {

void require(bool ok, const char* description) {
  if (!ok) throw std::runtime_error(description);
}

void checkCatalogLoginPrompt() {
  using Login = t3k::CatalogLoginIntent;
  struct Prompt {
    bool busy = false;
    bool restoring = false;
    bool account = false;
    std::string code, status;
    bool signedIn() const { return account; }
    bool requesting() const { return busy; }
    bool refreshing() const { return restoring; }
    void cancel() { busy = restoring = false; code.clear(); }
    void start() { cancel(); busy = true; }
  } auth;
  Login login;
  require(Login::retry(auth, true) && !Login::retry(auth, true),
          "A second retry must not replace a pending request");
  auth.busy = false;
  auth.code = "TEST";
  require(!Login::retry(auth, true) && auth.code == "TEST", "A delayed retry discarded a new code");
  auth.status = "Code ready";
  login.dismiss(auth);
  require(auth.code.empty() && auth.status.empty() && !Login::retry(auth, false),
          "Back must clear the prompt and ignore delayed retries");
  auth.busy = auth.restoring = true;
  auth.status = "Restoring";
  login.request();
  login.dismiss(auth);
  require(auth.busy && auth.restoring && auth.status == "Restoring" && !Login::retry(auth, true),
          "Dismissing the prompt interrupted a deferred restore");
  auth.busy = auth.restoring = false;
  require(!login.take(false, false), "Reopening the editor replayed a dismissed login");
  auth.account = true;
  require(!Login::retry(auth, true), "A stale retry restarted sign-in after a restore");

  constexpr auto limit = "Too many sign-in requests. Try again later.";
  require(Login::startFailure(0, true, "invalid_client") == "Could not reach TONE3000. Check your connection." &&
          Login::startFailure(400, false, "invalid_client") ==
              "TONE3000 did not recognize this app. Check for updates." &&
          Login::startFailure(429, false, {}) == limit && Login::startFailure(400, false, "slow_down") == limit &&
          Login::startFailure(200, false, "unexpected data") == "TONE3000 returned an invalid sign-in response." &&
          Login::startFailure(503, false, "unexpected data") == "TONE3000 is unavailable. Try again later." &&
          Login::startFailure(401, false, "unexpected data") == "TONE3000 rejected the sign-in request.",
          "Initial sign-in errors must use distinct local messages");
}

void checkCatalogGrant() {
  checkCatalogLoginPrompt();
  using Policy = t3k::CatalogRefreshPolicy;
  using Activity = Policy::Activity;
  Policy editor;
  for (int frame = 0; frame < 120; ++frame)
    require(!editor.beginRestore(Activity::idle, true), "Editor idle requested saved sign-in");
  require(!editor.beginRestore(Activity::catalogAction, false),
          "Catalog without a client ID requested saved sign-in");
  require(editor.beginRestore(Activity::catalogAction, true), "First catalog action skipped restore");
  require(!editor.beginRestore(Activity::catalogAction, true), "Catalog repeated the saved sign-in lookup");
  Policy otherEditor;
  require(otherEditor.beginRestore(Activity::catalogAction, true), "Editors shared a restore flag");
  Policy explicitAccountChange;
  explicitAccountChange.discardRestore();
  require(!explicitAccountChange.beginRestore(Activity::catalogAction, true),
          "A deferred lookup could resurrect the previous account");
  t3k::CatalogLoginIntent login;
  require(!login.take(false, false), "An idle editor started a login");
  login.request();
  require(!login.take(true, false) && login.take(false, false) && !login.take(false, false),
          "Login during a failed restore must start exactly one device sign-in");
  login.request();
  require(!login.take(true, false) && !login.take(false, true) && !login.take(false, false),
          "A completed restore must consume the old Login click");
  login.request();
  login.cancel();
  require(!login.take(false, false), "Closing the catalog must cancel deferred login");
  require(Policy::signOutStatus(true) == "Signed out",
          "Successful explicit logout must report signed out");
  require(Policy::signOutStatus(false) == "Could not clear TONE3000 sign-in",
          "Failed explicit logout must expose the persistent erase failure");
}

constexpr unsigned renderBlockFrames = 128;
constexpr unsigned renderInputBlocks = 64;

template <typename Process>
std::vector<float> renderBlocks(Process process, unsigned tailFrames = 0) {
  pulp::audio::Buffer<float> input(2, 128);
  pulp::audio::Buffer<float> output(2, 128);
  const auto inView = std::as_const(input).view();
  auto outView = output.view();
  std::vector<float> samples;
  const unsigned tailBlocks = tailFrames / renderBlockFrames + (tailFrames % renderBlockFrames != 0);
  for (unsigned block = 0; block < renderInputBlocks + tailBlocks; ++block) {
    if (block < renderInputBlocks) {
      for (unsigned i = 0; i < renderBlockFrames; ++i) {
        const auto frame = static_cast<float>(block * renderBlockFrames + i);
        input.channel(0)[i] = 0.07f * std::sin(frame * 0.025f);
        input.channel(1)[i] = 0.08f * std::sin(frame * 0.067f);
      }
    } else if (block == renderInputBlocks) {
      std::ranges::fill(input.channel(0), 0.0f);
      std::ranges::fill(input.channel(1), 0.0f);
    }
    process(outView, inView);
    for (std::size_t i = 0; i < output.num_channels(); ++i) {
      const auto channel = output.channel(i);
      samples.insert(samples.end(), channel.begin(), channel.end());
    }
  }
  return samples;
}

std::vector<float> render(pulp::format::HeadlessHost& host, unsigned tailFrames = 0) {
  return renderBlocks([&](auto& out, const auto& in) { host.process(out, in); }, tailFrames);
}

namespace ir_test {

constexpr double tolerance = 1e-5;  // -100 dBFS

// Stereo IEEE float WAV.
std::vector<uint8_t> stereoWav(unsigned frames, unsigned sampleRate = 48000) {
  std::vector<uint8_t> wav(44 + frames * 8);
  const auto put = [&](unsigned offset, uint32_t value, unsigned bytes = 4) {
    for (unsigned i = 0; i < bytes; ++i) wav[offset + i] = static_cast<uint8_t>(value >> (8 * i));
  };
  std::memcpy(wav.data(), "RIFF", 4);
  put(4, 36 + frames * 8);
  std::memcpy(wav.data() + 8, "WAVEfmt ", 8);
  put(16, 16);
  put(20, 3, 2);
  put(22, 2, 2);
  put(24, sampleRate);
  put(28, sampleRate * 8);
  put(32, 8, 2);
  put(34, 32, 2);
  std::memcpy(wav.data() + 36, "data", 4);
  put(40, frames * 8);
  return wav;
}

void setSample(std::vector<uint8_t>& wav, unsigned frame, unsigned channel, float sample) {
  const auto bits = std::bit_cast<uint32_t>(sample);
  for (unsigned b = 0; b < 4; ++b)
    wav[44 + frame * 8 + channel * 4 + b] = static_cast<uint8_t>(bits >> (8 * b));
}

void checkSparseIrTails() {
  struct Event {
    unsigned frame;
    std::array<float, 2> value;
  };
  constexpr auto impulses = std::to_array<Event>({
      {13, {.5f, -.25f}}, {141, {-.25f, .75f}}, {1023, {.375f, 0}},
      {2051, {0, -.5f}}, {4093, {-.625f, .25f}}, {8205, {.25f, -.375f}}});
  constexpr std::array groups{1u, 73u, 257u, 31u, 511u, 127u};
  t3k::CabinetStage stage;
  // Total IR frames are 48001, 96127, 96128, 96129, and 480000.
  for (unsigned remainder : {47873u, 95999u, 96000u, 96001u, 479872u}) {
    // Exercise late partition edges after the direct FIR head.
    const unsigned frames = 128 + remainder;
    constexpr unsigned block = 2048;
    constexpr unsigned split = 4096;
    const unsigned late = std::min(frames - 2, 128u + 22 * 4096);
    const auto taps = std::to_array<Event>({
        {0, {.75f, -.5f}}, {127, {-.25f, .125f}}, {128, {.5f, .25f}}, {129, {.125f, -.375f}},
        {block - 1, {.25f, -.5f}}, {block, {-.125f, .25f}},
        {split - 1, {-.375f, .5f}}, {split, {.25f, -.125f}}, {split + 1, {.5f, .375f}},
        {6144, {-.25f, .5f}}, {8192, {.125f, .375f}}, {10240, {.375f, -.25f}},
        {late - 1, {.125f, -.25f}}, {late, {-.5f, .375f}}, {frames - 1, {.375f, -.625f}}});
    for (std::size_t i = 0; i < taps.size(); ++i) {
      require(taps[i].frame < frames, "Sparse IR tap fell outside the kernel");
      for (std::size_t j = 0; j < i; ++j)
        require(taps[i].frame != taps[j].frame, "Sparse IR fixture reused a tap offset");
    }

    auto wav = stereoWav(frames);
    // Direct sparse convolution, including overlapping responses and a silent guard.
    const unsigned count = impulses.back().frame + frames + 128;
    std::vector<std::array<float, 2>> input(count);
    std::vector<std::array<double, 2>> expected(count);
    for (const auto& impulse : impulses) input[impulse.frame] = impulse.value;
    double energy = 0;
    for (const auto& tap : taps) {
      for (unsigned c : {0u, 1u}) {
        setSample(wav, tap.frame, c, tap.value[c]);
        const double weight = tap.value[c];
        energy += weight * weight;
        for (const auto& impulse : impulses)
          expected[impulse.frame + tap.frame][c] += impulse.value[c] * weight;
      }
    }
    const double gain = 1.0 / std::sqrt(energy);  // Shared stereo energy exceeds unity.
    stage.load(wav);
    for (unsigned pass : {0u, 1u}) {
      if (pass) {
        // Reprepare mid-partition with both recent input and delayed work outstanding.
        for (unsigned i = 0; i < 4119; ++i)
          for (unsigned c : {0u, 1u}) stage.processWet(input[i][c], c);
      }
      stage.prepare(48000);
      require(stage.stereo() && stage.tailSamples() == static_cast<int>(frames - 1),
              "Long stereo IR lost a channel or changed length");
      unsigned group = pass;
      for (unsigned start = 0; start < count;) {
        const unsigned stop = std::min(count, start + groups[group++ % groups.size()]);
        // Process one channel per group so group sizes vary the channel interleaving.
        for (unsigned c : {0u, 1u}) {
          for (unsigned i = start; i < stop; ++i) {
            const float actual = stage.processWet(input[i][c], c);
            const double target = expected[i][c] * gain;
            if (!(std::abs(actual - target) <= tolerance)) {
              std::cerr << "IR frames=" << frames << " pass=" << pass << " channel=" << c
                        << " frame=" << i << " expected=" << target << " actual=" << actual << '\n';
              throw std::runtime_error("Stereo IR residual exceeded -100 dBFS or was nonfinite");
            }
          }
        }
        start = stop;
      }
    }
  }
}

// Large opposite sections cancel at steady state. Losing every small
// contribution in a float accumulator exceeds the wet and mixed tolerances.
void checkLongIrCancellation() {
  constexpr unsigned length = 462848;
  auto wav = stereoWav(length);
  for (unsigned channel : {0u, 1u}) {
    setSample(wav, 0, channel, -.125f);
    setSample(wav, length - 1, channel, .125f);
    for (unsigned i = 0; i < 2048; ++i) {
      setSample(wav, 128 + i, channel, -1.f / 128);
      setSample(wav, 6144 + i, channel, 1.f / 128);
    }
    for (unsigned j = 1; j <= 54; ++j)
      setSample(wav, 4224 + j * 8192, channel, 0x1p-20f);
  }
  t3k::CabinetStage stage;
  stage.load(wav);
  stage.prepare(48000);
  constexpr float wet = .5f * 54 * 0x1p-20f;  // Stereo energy is below one.
  constexpr float mixed = (.5f + wet) * .5f;
  double worstWet = 0, worstMixed = 0;
  for (unsigned frame = 0; frame <= 480000; ++frame) {
    const double left = stage.processWet(.5f, 0);
    const double right = stage.process(.5f, 1);
    if (frame + 1 < length) continue;
    require(std::isfinite(left) && std::isfinite(right), "Nonfinite long IR output");
    worstWet = std::max(worstWet, std::abs(left - wet));
    worstMixed = std::max(worstMixed, std::abs(right - mixed));
  }
  std::cout << "Long IR cancellation error wet=" << worstWet << " mixed=" << worstMixed << '\n';
  require(worstWet <= tolerance && worstMixed <= tolerance, "Long IR lost quiet taps under cancellation");
}

void checkIrReloadBeforePrepare() {
  t3k::CabinetStage stage;
  for (const auto length : {129u, 48001u, 129u}) {
    auto wav = stereoWav(length);
    setSample(wav, 0, 0, .25f);
    setSample(wav, length - 1, 1, -.25f);
    stage.load(wav);
    require(!stage.active(), "Reload left stale convolution active");
    for (unsigned i = 0; i < 256; ++i)
      require(stage.process(.5f, 0) == .5f && stage.processWet(-.25f, 1) == -.25f,
              "Unprepared reload entered previous convolver");
    stage.prepare(48000);
    require(stage.active(), "Valid IR did not reactivate");
  }
}

void checkIrReprepareAtPartitionBoundary() {
  constexpr unsigned frames = 48001;
  auto wav = stereoWav(frames);
  for (unsigned c : {0u, 1u}) {
    const float sign = c == 0 ? 1.0f : -1.0f;
    setSample(wav, 0, c, sign * .5f);
    setSample(wav, 127, c, sign * .125f);
    setSample(wav, 128, c, sign * .375f);
    setSample(wav, 4096, c, sign * .25f);
    setSample(wav, frames - 1, c, sign * .25f);
  }

  for (const bool useStereo : {true, false}) {
    t3k::CabinetStage reset;
    t3k::CabinetStage fresh;
    reset.load(wav);
    fresh.load(wav);
    reset.prepare(48000, useStereo);
    fresh.prepare(48000, useStereo);
    require(reset.stereo() == useStereo, "IR reprepare changed stereo playback mode");

    // Reset with a partially accumulated large transform and old output pending.
    for (unsigned frame = 0; frame < 5248; ++frame) {
      reset.processWet(frame == 0 ? .2f : 0.0f, 0);
      reset.processWet(frame == 0 ? -.3f : 0.0f, 1);
    }
    reset.prepare(48000, useStereo);

    for (unsigned frame = 0; frame < 8192; ++frame) {
      const std::array input{
          frame == 11 ? .35f : 0.0f,
          frame == 23 ? -.45f : 0.0f,
      };
      for (unsigned c : {0u, 1u}) {
        const auto actual = reset.processWet(input[c], c);
        const auto expected = fresh.processWet(input[c], c);
        require(std::abs(actual - expected) <= tolerance,
                "IR reprepare at a 128-frame boundary retained stale channel tail state");
      }
    }
  }
}

// A 96 kHz IR is trimmed before conversion to the 48 kHz chain. At this
// exact 2:1 ratio the Butterworth even and odd phases each decay geometrically.
// Check the decimated impulse directly, independently of the production filter.
void checkResampledIrTail() {
  constexpr unsigned lead = 37, frames = 48001, trail = 91;
  auto wav = stereoWav(lead + 2 * frames + trail, 96000);
  setSample(wav, lead, 0, .375f);
  setSample(wav, lead + 257, 1, -.25f);
  setSample(wav, lead + 2 * frames - 2, 0, .125f);
  setSample(wav, lead + 2 * frames - 1, 1, -.125f);  // Last odd tap fixes trim length.

  t3k::CabinetStage stage;
  stage.load(wav);
  stage.prepare(48000);
  require(stage.stereo() && stage.tailSamples() == static_cast<int>(frames - 1),
          "96 kHz IR did not trim and resample to the expected duration");
  // The fixture's joint energy after conversion is below one, so gain is unity.
  constexpr double b0 = 1.0 - std::numbers::sqrt2 / 2.0;
  constexpr double decay = 2.0 * std::numbers::sqrt2 - 3.0;
  double left = .375 * b0, right = 0;
  for (unsigned i = 0; i < frames + 128; ++i) {
    if (i == 129) right = -.25 * 2 * b0;  // Odd tap 257 first contributes at 258.
    if (i == frames - 1) left += .125 * b0;
    const float impulse = i == 0 ? 1.f : 0.f;
    require(std::abs(stage.processWet(impulse, 0) - (i < frames ? 2 * left : 0)) <= tolerance &&
                std::abs(stage.processWet(impulse, 1) - (i < frames ? 2 * right : 0)) <= tolerance,
            "96 kHz stereo IR residual exceeded -100 dBFS or was nonfinite");
    // At source sample 2 the first tap still contributes through b2 = b0.
    // Subsequent even samples have only the feedback term until the final tap.
    left = decay * left + (i == 0 ? .375 * b0 : 0.0);
    right *= decay;
  }
}

void checkDenseIrMix() {
  // A dense long kernel and dense input use a sliding sum for the direct
  // double reference, avoiding a dense O(N^2) convolution in the test.
  constexpr unsigned frames = 48001;
  constexpr unsigned inputFrames = 4096;
  constexpr std::array taps{.005f, -.003f};
  const unsigned outputFrames = inputFrames + frames - 1;
  auto wav = stereoWav(frames);
  for (unsigned i = 0; i < frames; ++i)
    for (unsigned c : {0u, 1u}) setSample(wav, i, c, taps[c]);

  std::vector<float> input(outputFrames);
  for (unsigned frame = 0; frame < inputFrames; ++frame) {
    input[frame] = static_cast<float>(.021 * std::sin(.013 * frame) +
                                           .017 * std::cos(.037 * frame) +
                                           .0003 * (frame % 19));
  }
  input[inputFrames - 1] = .25f;
  const double energy = frames *
      (static_cast<double>(taps[0]) * taps[0] +
       static_cast<double>(taps[1]) * taps[1]);
  const double gain = 1.0 / std::sqrt(energy);
  t3k::CabinetStage stage;
  stage.load(wav);
  stage.prepare(48000);
  require(stage.stereo() && stage.defaultMix() == .5f, "Long IR lost its stereo mix");
  double window = 0;
  for (unsigned i = 0; i < outputFrames; ++i) {
    window += input[i];
    if (i >= frames) window -= input[i - frames];
    for (unsigned c : {0u, 1u}) {
      const float sign = c == 0 ? 1.f : -1.f;
      const double expected = .5 * sign * (input[i] + window * taps[c] * gain);
      if (i == outputFrames - 1)
        require(std::abs(expected) > 1e-4, "Dense reference did not reach the final tap");
      require(std::abs(stage.process(sign * input[i], c) - expected) <= tolerance,
              "Dense stereo IR mix exceeded -100 dBFS residual or was nonfinite");
    }
  }
}

}  // namespace ir_test

void checkBranchInput() {
  using pulp::format::HeadlessHost;
  constexpr uint32_t branch = 1, fromRight = 2, merge = 32, mergeFromRight = 64, leftInput = 0x100;
  const auto emptyBranch = [](uint32_t route) {
    std::vector<uint8_t> bytes{'T', '3', 'R', '8', 0, 0, 0, 0};
    for (unsigned shift = 0; shift < 32; shift += 8)
      bytes.push_back(static_cast<uint8_t>(route >> shift));
    if (route & merge) bytes.resize(16);  // Zero merge offset.
    return bytes;
  };

  HeadlessHost source(createTone3000);
  auto& rig = static_cast<t3k::Processor&>(*source.processor());
  enum class Feed { stereo, leftPair, meanPair, antiPhase, mono };
  struct Playback {
    std::vector<float> samples;
    float inputPeak;
    bool operator==(const Playback&) const = default;
  };
  const auto play = [&](int rate, Feed feed) {
    HeadlessHost host(createTone3000);
    auto& restored = static_cast<t3k::Processor&>(*host.processor());
    require(host.load_state(source.save_state()) && restored.serialize_plugin_state() == rig.serialize_plugin_state(),
            "Host round trip changed the input route");
    const int channels = feed == Feed::mono ? 1 : 2;
    host.prepare(rate, renderBlockFrames, channels, channels);
    restored.setMetering(true);
    pulp::audio::Buffer<float> input(channels, renderBlockFrames), output(channels, renderBlockFrames);
    auto out = output.view();
    Playback result;
    for (unsigned block = 0; block < renderInputBlocks; ++block) {
      for (unsigned i = 0; i < renderBlockFrames; ++i) {
        const float frame = static_cast<float>(block * renderBlockFrames + i);
        const float l = .2f * std::sin(frame * .025f);
        const float r = .1f * std::sin(frame * .067f);
        input.channel(0)[i] = feed == Feed::meanPair ? (l + r) * .5f : l;
        if (channels == 2)
          input.channel(1)[i] = feed == Feed::stereo ? r :
              feed == Feed::antiPhase ? -l : input.channel(0)[i];
      }
      host.process(out, std::as_const(input).view());
      // Duplicate mono output for comparison with the same signal on both lanes.
      for (int channel : {0, channels - 1}) {
        const auto data = output.channel(channel);
        result.samples.insert(result.samples.end(), data.begin(), data.end());
      }
    }
    restored.setMetering(false);
    result.inputPeak = restored.takeMeterPeaks().input;
    return result;
  };
  const auto check = [&](bool leftOnly) {
    for (int rate : {44100, 48000, 96000}) {
      const auto left = play(rate, Feed::leftPair);
      const auto stereo = play(rate, Feed::stereo);
      require(stereo.inputPeak > .01f &&
              std::ranges::all_of(stereo.samples, [](float x) { return std::isfinite(x); }) &&
              std::ranges::any_of(stereo.samples, [](float x) { return std::abs(x) > .001f; }),
              "Stereo input or output was silent or nonfinite");
      require(play(rate, Feed::mono) == left, "Mono input changed audio or input metering");
      const auto opposite = play(rate, Feed::antiPhase);
      if (leftOnly) {
        require(stereo == left && opposite == left, "Flagged branch did not use Left for audio and meter");
      } else {
        require(stereo == play(rate, Feed::meanPair) && stereo != left,
                "Legacy or serial audio and meter did not use the stereo average");
        require(opposite.inputPeak == 0 &&
                std::ranges::all_of(opposite.samples, [](float x) { return x == 0; }),
                "Averaged anti-phase input did not cancel");
      }
    }
  };

  // Opposite input channels cancel only when the saved route averages them.
  // Read from the same headless host through the editor-facing tuner API.
  const auto checkTuner = [&](bool leftOnly, bool opposite) {
    for (int rate : {44100, 48000, 96000}) {
      HeadlessHost host(createTone3000);
      require(host.load_state(source.save_state()), "Could not restore the tuner input route");
      host.prepare(rate, renderBlockFrames, 2, 2);
      auto& tuner = static_cast<t3k::Processor&>(*host.processor()).tuner();
      require(tuner.open(), "Could not open the branch tuner");
      pulp::audio::Buffer<float> in(2, renderBlockFrames), out(2, renderBlockFrames);
      auto output = out.view();
      t3k::TunerInput::Reading reading;
      for (unsigned start = 0; start < static_cast<unsigned>(rate) / 5; start += renderBlockFrames) {
        for (unsigned i = 0; i < renderBlockFrames; ++i) {
          const auto sample = static_cast<float>(.2 * std::sin(2 * std::numbers::pi * 110 * (start + i) / rate));
          in.channel(0)[i] = sample;
          in.channel(1)[i] = opposite ? -sample : static_cast<float>(
              .2 * std::sin(2 * std::numbers::pi * 220 * (start + i) / rate));
        }
        host.process(output, std::as_const(in).view());
        reading = tuner.read();
      }
      tuner.close();
      if (leftOnly)
        require(reading.note == 9 && std::abs(reading.frequency - 110) < .5,
                opposite ? "Flagged branch tuner lost the left note to phase cancellation"
                         : "Flagged branch tuner did not select 110 Hz on Left over 220 Hz on Right");
      else
        require(reading.frequency == 0, "Legacy tuner did not average opposite inputs");
    }
  };

  check(false);  // Empty serial rig.
  checkTuner(false, true);
  for (uint32_t route : {branch, branch | fromRight, branch | merge,
                         branch | fromRight | merge | mergeFromRight}) {
    for (uint32_t flag : {0u, leftInput}) {
      const auto bytes = emptyBranch(route | flag);
      require(rig.deserialize_plugin_state(bytes) && rig.serialize_plugin_state() == bytes,
              "Empty T3R8 branch did not round trip");
      check(flag != 0);
      checkTuner(flag != 0, true);
      // Polarity alone cannot distinguish the two channels by pitch.
      if (flag) checkTuner(true, false);
    }
  }

  require(rig.deserialize_plugin_state(emptyBranch(branch | fromRight | leftInput)),
          "Could not restore the right branch for the bypass check");
  constexpr std::string_view linear = R"({"version":"0.5.0","architecture":"Linear","sample_rate":48000,
      "config":{"receptive_field":1,"bias":false},"weights":[1.0]})";
  rig.loadCatalogAsset({linear.begin(), linear.end()}, true, true);
  auto settings = rig.blockSettings(0);
  require(settings.has_value(), "Missing branch test model");
  settings->enabled = false;
  require(rig.setBlockSettings(0, *settings), "Could not bypass the branch test model");
  check(true);
  const auto before = rig.serialize_plugin_state();
  for (uint32_t route : {leftInput, branch | leftInput | mergeFromRight, branch | leftInput | 0x200u})
    require(!rig.deserialize_plugin_state(emptyBranch(route)) && rig.serialize_plugin_state() == before,
            "Invalid T3R8 route was accepted or damaged the active rig");
}

void checkGpuPreferenceState(const std::filesystem::path& model) {
  using pulp::format::HeadlessHost;
  HeadlessHost original(createTone3000), reopened(createTone3000);
  auto& first = static_cast<t3k::Processor&>(*original.processor());
  auto& next = static_cast<t3k::Processor&>(*reopened.processor());
  require(!first.gpuStatus().requested && !next.gpuStatus().requested,
          "New instances must start on CPU");
  first.loadModel(model);
  const auto off = first.serialize_plugin_state();
  const auto offState = original.save_state();
  const auto tagged = [](const std::vector<uint8_t>& data, char value) {
    const std::array<uint8_t, 4> tag{'T', '3', 'G', static_cast<uint8_t>(value)};
    return data.size() > tag.size() && std::equal(tag.begin(), tag.end(), data.begin());
  };
  require(tagged(off, '0'), "A new A1 did not save its default CPU preference");
  first.setGpuRequested(true);
  const auto on = first.serialize_plugin_state();
  const auto onState = original.save_state();
  require(tagged(on, '1') && on.size() == off.size() &&
          std::equal(on.begin() + 4, on.end(), off.begin() + 4),
          "An explicit GPU preference changed the model or was not recorded");
  for (const auto* state : {&offState, &onState, &offState}) {
    require(reopened.load_state(*state) && next.gpuStatus().requested == (state == &onState) &&
            reopened.save_state() == *state, "Host round trip changed the GPU preference");
  }
  const std::vector<uint8_t> legacy(off.begin() + 4, off.end());
  require(next.deserialize_plugin_state(on) && next.gpuStatus().requested &&
          next.deserialize_plugin_state(legacy) && !next.gpuStatus().requested &&
          next.serialize_plugin_state() == legacy, "Untagged legacy CPU project changed");
  reopened.prepare(48000, 128, 2, 2);
  require(!next.gpuStatus().requested && !next.gpuStatus().latencySamples && !next.latency_samples(),
          "Untagged CPU project acquired GPU latency");
  for (const auto& invalid : {std::vector<uint8_t>{'T', '3', 'G', '0'},
                              std::vector<uint8_t>{'T', '3', 'G', '1'},
                              std::vector<uint8_t>{'T', '3', 'G', '2'}}) {
    require(!next.deserialize_plugin_state(invalid) && next.serialize_plugin_state() == legacy,
            "Invalid GPU preference damaged a restored project");
  }
  auto duplicate = on;
  duplicate.insert(duplicate.begin(), off.begin(), off.begin() + 4);
  require(!next.deserialize_plugin_state(duplicate) && next.serialize_plugin_state() == legacy,
          "Conflicting CPU and GPU tags were accepted");
  // A direct choice of CPU on a tagless project records intent without
  // rebuilding a running stage or changing its waveform.
  HeadlessHost reference(createTone3000);
  auto& control = static_cast<t3k::Processor&>(*reference.processor());
  require(control.deserialize_plugin_state(legacy), "Could not restore the legacy CPU control");
  reference.prepare(48000, 128, 2, 2);
  const auto initial = render(reference);
  require(render(reopened) == initial, "Legacy CPU reference did not match before selection");
  const auto active = next.catalogReplaceTarget(0).value().identity.lock();
  next.setGpuRequested(false);
  require(next.serialize_plugin_state() == off && reopened.save_state() == offState,
          "A direct CPU choice on a legacy project did not persist");
  const auto continuation = render(reference);
  require(active && active == next.catalogReplaceTarget(0).value().identity.lock() &&
          !next.latency_samples() && continuation != initial && render(reopened) == continuation,
          "Selecting CPU on a legacy project interrupted CPU history");

  require(next.deserialize_plugin_state(legacy), "Could not reload a legacy CPU project");
  next.clearBlocks();
  const auto cleared = next.serialize_plugin_state();
  require(!tagged(cleared, '0') && !tagged(cleared, '1') && !next.gpuStatus().requested &&
          next.undoChain() && next.serialize_plugin_state() == legacy &&
          next.redoChain() && next.serialize_plugin_state() == cleared && next.undoChain(),
          "Clear or undo/redo changed the legacy preference");
  next.setGpuRequested(true);
  next.setGpuRequested(false);
  require(next.serialize_plugin_state() == off, "A new CPU choice on a legacy project did not persist");
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
  require(next.deserialize_plugin_state(legacy) &&
              next.setGpuDelayChoice(false, t3k::GpuDelayChoice::lower),
          "Legacy CPU project could not select a preview delay");
  const auto legacyDelay = next.serialize_plugin_state();
  require(legacyDelay.size() > 10 && std::memcmp(legacyDelay.data(), "T3G0T3D1", 8) == 0 &&
              legacyDelay[8] == 1 && legacyDelay[9] == 0,
          "A delay choice on a tagless project was not saved explicitly");
#endif
  std::cout << "New instance, legacy CPU, explicit CPU/GPU and same-session preference restores passed.\n";
}

// A parsed A2 tier and a generic GPU preference do not establish a prepared
// NeuralA2 program. Exercise the actual processor and its saved preference.
void checkA2GpuPreference() {
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
  if (!t3k::a2::previewDigest(t3k::currentA2RecordId(t3k::A2CalibrationKind::Lite)).empty() ||
      !t3k::a2::previewDigest(t3k::currentA2RecordId(t3k::A2CalibrationKind::Full)).empty()) {
    std::cout << "Matching preview record: use the dedicated passive and live-path controls.\n";
    return;
  }
#endif
  const auto signalBytes = t3k::fixtures::a2SignalBytes();
  pulp::format::HeadlessHost source(createTone3000);
  auto& processor = static_cast<t3k::Processor&>(*source.processor());
  processor.loadCatalogAsset(signalBytes, true, false);
  require(processor.blockHasTiers(0), "A2 fixture did not expose Lite and Full");
  require(!processor.gpuStatus().requested, "A new A2 rig selected the GPU");
  for (const int rate : {44100, 48000, 96000}) {
    // Restore the compact model before prepare, and an edited serial block
    // into an already prepared host to cover the per-block gain ramp.
    for (const bool edited : {false, true}) {
      std::vector<float> lite;
      for (const float size : {0.0f, 1.0f}) {
        auto settings = processor.blockSettings(0).value();
        settings.modelSize = size;
        settings.output = edited ? 0.45f : 0.5f;
        require(processor.setBlockSettings(0, settings), "Could not select A2 tier");
        const auto restored = [&](bool requested) {
          processor.setGpuRequested(requested);
          pulp::format::HeadlessHost host(createTone3000);
          if (edited) host.prepare(rate, renderBlockFrames, 2, 2);
          require(host.load_state(source.save_state()), "Could not restore A2 state");
          if (!edited) host.prepare(rate, renderBlockFrames, 2, 2);
          const auto& rig = static_cast<t3k::Processor&>(*host.processor());
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
          require(rig.gpuStatus().a2Refusal == "waiting_host_shape",
                  "Preview A2 guessed a host cell before realtime callbacks");
          pulp::format::ProcessContext context;
          context.process_mode = pulp::format::ProcessMode::Realtime;
          context.render_speed_hint = pulp::format::RenderSpeedHint::Realtime;
          const auto samples = renderBlocks([&](auto& out, const auto& in) {
            host.process(out, in, context);
          });
#else
          const auto samples = render(host);
#endif
          const auto status = rig.gpuStatus();
          require(rig.blockSettings(0).value() == settings && status.requested == requested &&
                      !status.available && !status.gpuEligibleStages && status.cpuStages == 1 &&
                      !status.gpuStages && !status.gpuBlocks && !status.fallbackBlocks &&
                      !status.latencySamples && !status.gpuActive(),
                  "A2 restore lost the selected tier or reported GPU processing");
          require(status.a2LiteStages == (size == 0.0f) && status.a2FullStages == (size == 1.0f) &&
                      status.activeA2GpuStages == 0, "A2 restore reported an incorrect active tier");
#if T3K_HAS_A2_PROVIDER_API
          const auto kind = size == 0.0f ? t3k::A2CalibrationKind::Lite : t3k::A2CalibrationKind::Full;
          const auto expected = t3k::fixtures::expectedA2Refusal(t3k::currentA2RecordId(kind));
#else
          constexpr std::string_view expected = "sdk_unavailable";
#endif
          if (status.a2Refusal != expected)
            std::cerr << "A2 refusal rate=" << rate << " tier=" << size << " requested=" << requested
                      << " expected=" << expected << " actual=" << status.a2Refusal << '\n';
          require(status.a2Refusal == expected, "A2 restore lost its CPU refusal code");
          if (pulp::gpu_audio::forced_unavailable_reason() == pulp::gpu_audio::GpuAudioUnavailableReason::None)
            require(status.problem == t3k::explainA2Gpu(expected).detail,
                    "A2 restore lost its CPU eligibility reason");
          return samples;
        };
        const auto cpu = restored(false);
        require(std::ranges::all_of(cpu, [](float x) { return std::isfinite(x); }) &&
                    std::ranges::any_of(cpu, [](float x) { return std::abs(x) > 1e-6f; }) &&
                    restored(true) == cpu,
                "A2 GPU preference changed CPU audio or produced invalid output");
        if (size == 0.0f) lite = cpu;
        else require(cpu != lite, "A2 Lite and Full rendered the same signal");
      }
    }
    std::cout << rate << " Hz: A2 Lite/Full CPU restore matched with GPU preference off and on"
              << " (compact and edited serial)\n";
  }
}

void checkGpuEligibility(const std::filesystem::path& model) {
  using namespace pulp::gpu_audio;
#if defined(__APPLE__) && TARGET_OS_OSX
  t3k::a2_calibration_detail::HostText hostModelStorage{}, hostBuildStorage{};
  const auto hostModel = t3k::a2_calibration_detail::sysctlText("hw.model", hostModelStorage);
  const auto hostBuild = t3k::a2_calibration_detail::sysctlText("kern.osversion", hostBuildStorage);
  require(!hostModel.empty() && !hostBuild.empty(), "Could not read the Mac model and build sysctls");
#else
  constexpr std::string_view hostModel{};
  constexpr std::string_view hostBuild{};
#endif
  const bool excludedHost = t3k::a1GpuRefusal({hostModel, hostBuild}) == t3k::a1GpuSafetyReason;
  if (!hostModel.empty() || !hostBuild.empty())
    std::cout << "A1 eligibility host: " << hostModel << " / " << hostBuild << '\n';
  const auto modelBytes = [&] {
    std::ifstream input(model, std::ios::binary);
    return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(input), {});
  }();
  require(!modelBytes.empty(), "A1 admission fixture was unreadable");
  {
    using Access = t3k::NamStageTestAccess;
    const t3k::GpuHostIdentity affected{"MacBookPro18,4", "26C62"};
    const t3k::GpuHostIdentity other{"MacBookPro18,3", "26C62"};
    t3k::NamStage stage;
    stage.load(modelBytes);
    Access::prepareWithIdentity(stage, std::span<const std::uint8_t>{}, 44100.0, 256, affected);
    require(stage.active() && stage.latencySamples() == 0 && stage.gpuProblem() == t3k::a1GpuSafetyReason,
            "A1 stage did not retain the injected profile refusal without GPU bytes");
    const auto refusal = stage.gpuProblem();
    t3k::Processor::GpuStatus stageStatus{.requested = true, .cpuStages = 1};
    stageStatus.noteModel(stage.gpuEligibility(), stage.gpuProblem());
    require(!stageStatus.available && describeGpuStatus(stageStatus) ==
                "CPU audio · GPU preferred · " + std::string(t3k::a1GpuSafetyReason),
            "A1 stage refusal did not reach the status text");
    t3k::NamStage cpu;
    cpu.load(modelBytes);
    for (const double rate : {44100.0, 48000.0, 96000.0}) {
      for (const int frames : {32, 64, 128, 256, 512, 1024}) {
        Access::prepareWithIdentity(stage, modelBytes, rate, frames, affected);
        Access::prepareWithIdentity(cpu, {}, rate, frames, other);
        require(stage.active() && stage.latencySamples() == 0 && stage.gpuProblem() == refusal,
                "Affected A1 profile started GPU delivery or retained GPU delay");
        t3k::GpuRigProtection actual, reference;
        for (int block = 0; block < 4; ++block) {
          const auto size = stage.chunkSize();
          for (std::size_t i = 0; i < size; ++i)
            stage.input()[i] = cpu.input()[i] = (i == 0 && block == 0) ? 0.25f : 0.0f;
          const auto* output = stage.process(size, actual);
          const auto* expected = cpu.process(size, reference);
          require(std::equal(output, output + size, expected),
                  "A1 profile refusal changed ordinary CPU samples");
        }
      }
    }
    stage.load(modelBytes);
    Access::prepareWithIdentity(stage, std::span<const std::uint8_t>{}, 44100.0, 128, other);
    require(stage.active() && stage.latencySamples() == 0 && stage.gpuProblem().empty(),
            "A1 stage kept a stale profile refusal after clear and reprepare");
  }
  pulp::format::HeadlessHost host(createTone3000);
  auto& processor = static_cast<t3k::Processor&>(*host.processor());
  host.prepare(48000, 128, 2, 2);
  const auto empty = processor.gpuStatus();
  require(!empty.requested && !empty.available && !empty.gpuEligibleStages &&
          empty.problem == "Load an A1 WaveNet model for GPU audio",
          "Empty rig did not explain how to enable GPU audio");
  processor.setGpuRequested(true);
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
  require(describeGpuStatus(processor.gpuStatus(), t3k::GpuStatusDetail::Summary) ==
              "CPU audio · pending", "Empty preview rig did not defer the GPU request");
  host.release();
  host.prepare(48000, 128, 2, 2);
#endif
  require(describeGpuStatus(processor.gpuStatus()) ==
          "CPU audio · GPU preferred · Load an A1 WaveNet model for GPU audio",
          "Empty rig lost the preference or exceeded the compact footer wording");
  processor.setGpuRequested(false);
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
  host.release();
  host.prepare(48000, 128, 2, 2);
#endif
  processor.loadModel(model);
  const auto loaded = processor.gpuStatus();
  require(loaded.gpuEligibleStages == 1 && loaded.cpuStages == 1 && !loaded.gpuStages &&
              !loaded.requested &&
              (excludedHost ? (!loaded.available && loaded.problem == t3k::a1GpuSafetyReason)
                            : (loaded.available && loaded.problem.empty())),
          excludedHost ? "Excluded A1 did not remain on CPU by default"
                       : "Eligible A1 did not start on CPU with GPU available");

  const auto retainedReason = [excludedHost](std::string_view reason) {
    return excludedHost ? t3k::a1GpuSafetyReason : reason;
  };
  constexpr std::string_view linear = R"({"version":"0.5.0","architecture":"Linear","sample_rate":48000,
      "config":{"receptive_field":1,"bias":false},"weights":[1.0]})";
  if (excludedHost) {
    const auto requireCpu = [](const t3k::Processor& rig) {
      const auto status = rig.gpuStatus();
      require(status.requested && !status.available && status.gpuEligibleStages == 1 && status.cpuStages == 1 &&
                  !status.gpuStages && !status.gpuActive() && !status.latencySamples &&
                  status.problem == t3k::a1GpuSafetyReason,
              "Excluded A1 did not keep its CPU-only status");
    };
    const auto cpuSaved = host.save_state();
    processor.setGpuRequested(true);
    requireCpu(processor);
    const auto preferred = host.save_state();
    processor.loadCatalogAsset({linear.begin(), linear.end()}, true, false, processor.catalogReplaceTarget(0).value());
    const auto replaced = processor.gpuStatus();
    require(replaced.requested && !replaced.available && replaced.cpuStages == 1 && !replaced.gpuStages &&
                !replaced.latencySamples && replaced.problem == t3k::gpuEligibilityText(t3k::GpuEligibility::NonWaveNet),
            "Replacing excluded A1 left a stale refusal");
    processor.loadCatalogAsset(modelBytes, true, false, processor.catalogReplaceTarget(0).value());
    requireCpu(processor);

    // Use actual host-size buffers, including sizes larger than the internal NAM chunk.
    for (const int rate : {44100, 48000, 96000}) {
      pulp::format::HeadlessHost restored(createTone3000), reference(createTone3000);
      require(restored.load_state(preferred), "Could not restore the excluded-host GPU preference");
      // Both instances must take the same restore path, including its startup fade.
      require(reference.load_state(cpuSaved), "Could not restore the CPU reference");
      const auto& cpuRig = static_cast<const t3k::Processor&>(*reference.processor());
      for (const int frames : {32, 64, 128, 256, 512, 1024}) {
        restored.prepare(rate, frames, 2, 2);
        reference.prepare(rate, frames, 2, 2);
        const auto& rig = static_cast<const t3k::Processor&>(*restored.processor());
        requireCpu(rig);
        const auto cpuStatus = cpuRig.gpuStatus();
        require(!cpuStatus.requested && !cpuStatus.gpuStages && cpuStatus.cpuStages == 1,
                "The restored reference did not stay on CPU");
        require(rig.latency_samples() == cpuRig.latency_samples(),
                "Excluded A1 added GPU latency to the CPU path");
        pulp::audio::Buffer<float> input(2, frames), actual(2, frames), expected(2, frames);
        for (int channel : {0, 1}) {
          std::ranges::fill(input.channel(channel), 0.0f);
          input.channel(channel)[0] = 0.2f;
        }
        bool audible = false;
        for (int block = 0; block < 8; ++block) {
          auto a = actual.view(), b = expected.view();
          restored.process(a, std::as_const(input).view());
          reference.process(b, std::as_const(input).view());
          for (int channel : {0, 1}) {
            require(std::ranges::equal(actual.channel(channel), expected.channel(channel)),
                    "Restored excluded A1 output differed from an independent CPU instance");
            for (const float sample : actual.channel(channel)) {
              require(std::isfinite(sample), "Excluded A1 produced a non-finite sample");
              audible |= std::abs(sample) > 1e-6f;
            }
          }
        }
        require(audible, "Excluded A1 produced only silence");
        requireCpu(rig);
      }
    }
    std::cout << "Excluded A1 matched CPU after restore at three rates, 32 to 1024 host frames.\n";
  }

  const auto unavailable = retainedReason("GPU audio is disabled by configuration");
  const auto software = retainedReason("Only a software GPU adapter is available");
  const auto unavailableText = "CPU audio · GPU preferred · " + std::string(unavailable);
  // A CPU-only sibling must neither veto the A1 choice nor lift a global refusal.
  {
    pulp::format::HeadlessHost mixed(createTone3000);
    auto& pair = static_cast<t3k::Processor&>(*mixed.processor());
    pair.setGpuRequested(false);  // Start on CPU before testing the opt-in and retry paths.
    pair.loadCatalogAsset({linear.begin(), linear.end()}, true, false);
    pair.loadModel(model, true);
    require(!pair.gpuStatus().available, "Unprepared mixed rig offered GPU audio");
    mixed.prepare(48000, 128, 2, 2);
    const auto candidate = pair.gpuStatus();
    require(candidate.available == !excludedHost && candidate.cpuStages == 2 && candidate.gpuEligibleStages == 1 &&
            !candidate.requested && !candidate.gpuStages &&
            candidate.problem == retainedReason(t3k::gpuEligibilityText(t3k::GpuEligibility::NonWaveNet)),
            "A CPU-only sibling vetoed a compatible A1");
    {
      ScopedGpuAudioForce force(GpuAudioForce::Unavailable);
      require(force.engaged() && !pair.gpuStatus().available, "Mixed rig ignored a global refusal");
      pair.setGpuRequested(true);
      require(!pair.gpuStatus().available && !pair.gpuStatus().gpuStages,
              "A failed mixed rig offered GPU audio");
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
      require(pair.gpuStatus().pendingGpuSwitch,
              "Mixed rig did not defer GPU selection before forced prepare");
      mixed.release();
      mixed.prepare(48000, 128, 2, 2);
#endif
    }
    const auto refused = pair.gpuStatus();
    require(!refused.available && refused.problem == unavailable &&
            describeGpuStatus(refused) == unavailableText,
            "A CPU-only sibling concealed the retained A1 provider failure");
    {
      ScopedGpuAudioForce force(GpuAudioForce::Software);
      require(force.engaged(), "Could not force a software GPU in the mixed rig");
      mixed.prepare(48000, 128, 2, 2);
      require(!pair.gpuStatus().available &&
              pair.gpuStatus().problem == "Only a software GPU adapter is available",
              "An active software-only override lost its specific refusal");
    }
    require(pair.gpuStatus().problem == software,
            "A CPU-only sibling concealed the retained refusal after retry");
    mixed.prepare(88200, 128, 2, 2);
    require(!pair.gpuStatus().available, "Mixed rig bypassed host-rate eligibility");
  }

  auto settings = processor.blockSettings(0).value();
  settings.enabled = false;
  require(processor.setBlockSettings(0, settings), "Could not bypass A1");
  processor.setGpuRequested(true);
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
  host.release();
  host.prepare(48000, 128, 2, 2);
#endif
  const auto checkDisabled = [](const t3k::Processor& proc) {
    const auto status = proc.gpuStatus();
    require(status.requested && !status.available && !status.gpuEligibleStages &&
            !status.gpuStages && !status.cpuStages && !status.latencySamples && !proc.latency_samples() &&
            status.problem == "Enable a bypassed A1 WaveNet model" &&
            describeGpuStatus(status) == "CPU audio · GPU preferred · Enable a bypassed A1 WaveNet model",
            "Bypassed A1 counted a stage, changed latency or gave the wrong enablement advice");
  };
  checkDisabled(processor);
  pulp::format::HeadlessHost restored(createTone3000), reference(createTone3000);
  const auto saved = host.save_state();
  require(restored.load_state(saved) && reference.load_state(saved), "Could not restore bypassed A1");
  restored.prepare(48000, 128, 2, 2);
  reference.prepare(48000, 128, 2, 2);
  auto& other = static_cast<t3k::Processor&>(*restored.processor());
  auto& control = static_cast<t3k::Processor&>(*reference.processor());
  checkDisabled(other);
  {
    processor.clearBlocks();
    const auto cleared = host.save_state();
    pulp::format::HeadlessHost reopened(createTone3000);
    require(reopened.load_state(cleared), "Could not restore a cleared GPU-preferred rig");
    reopened.prepare(48000, 128, 2, 2);
    auto& rig = static_cast<t3k::Processor&>(*reopened.processor());
    const auto status = rig.gpuStatus();
    require(!rig.blockCount() && !rig.latency_samples() && status.requested && !status.available &&
            !status.cpuStages && !status.gpuStages && reopened.save_state() == cleared &&
            describeGpuStatus(status) == "CPU audio · GPU preferred · Load an A1 WaveNet model for GPU audio",
            "Cleared rig lost the GPU preference, empty chain or guidance after restore");
    constexpr std::array<std::uint8_t, 4> tagOnly{'T', '3', 'G', '1'};
    require(!rig.deserialize_plugin_state(tagOnly) && reopened.save_state() == cleared,
            "Truncated GPU preference tag was accepted or altered the cleared rig");
  }
  {
    ScopedGpuAudioForce force(GpuAudioForce::Unavailable);
    require(force.engaged(), "Clear PULP_GPU_AUDIO_FORCE for the eligibility check");
    settings.enabled = true;
    require(other.setBlockSettings(0, settings) && control.setBlockSettings(0, settings),
            "Could not enable restored A1");
  }
  const auto failed = other.gpuStatus();
  require(failed.requested && !failed.available && failed.gpuEligibleStages == 1 &&
          failed.cpuStages == 1 && !failed.gpuStages && !failed.latencySamples &&
          failed.problem == unavailable &&
          describeGpuStatus(failed) == unavailableText,
          "Re-enabled A1 did not retain the GPU preference and fallback reason");
  {
    ScopedGpuAudioForce force(GpuAudioForce::Software);
    require(force.engaged(), "Could not force a software-only GPU adapter");
    restored.prepare(48000, 128, 2, 2);
    reference.prepare(48000, 128, 2, 2);
  }
  const auto retried = other.gpuStatus();
  require(retried.requested && !retried.available && !retried.gpuStages &&
          retried.problem == software,
          "Reprepare did not retry the requested GPU provider");
  const auto initial = render(reference);
  require(render(restored) == initial &&
          std::ranges::any_of(initial, [](float value) { return std::abs(value) > 1e-6f; }),
          "CPU fallback reference differed or was silent before changing the preference");
  const auto active = other.catalogReplaceTarget(0).value().identity.lock();
  other.setGpuRequested(false);
  const auto cpu = other.gpuStatus();
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
  require(cpu.pendingGpuSwitch, "CPU request did not remain pending on the prepared rig");
#endif
  require(!cpu.requested && !cpu.available && cpu.problem == retried.problem &&
          describeGpuStatus(cpu) == "CPU audio · " + std::string(software)
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
              + " · GPU switch pending until next host prepare"
#endif
          &&
          active && active == other.catalogReplaceTarget(0).value().identity.lock(),
          "Clearing the request reset CPU processing or erased the GPU failure");
  const auto continuation = render(reference);
  require(continuation != initial && render(restored) == continuation,
          "Clearing a GPU preference changed the uninterrupted CPU waveform");
  restored.prepare(48000, 128, 2, 2);
  if (excludedHost)
    require(!other.gpuStatus().available && other.gpuStatus().problem == t3k::a1GpuSafetyReason,
            "Excluded-host CPU preparation lost its stable A1 refusal");
  else
    require(other.gpuStatus().available && other.gpuStatus().problem.empty(),
            "Successful CPU preparation retained a stale GPU failure");
  t3k::Processor::GpuStatus status{.requested = true};
  status.addGpuStage({.selected_engine = GpuAudioEngine::Cpu},
                     {.gpu_blocks = 1, .cpu_fallback_blocks = 7});
  require(!status.gpuActive() && describeGpuStatus(status).starts_with("CPU fallback ·"),
          "Older GPU deliveries hid CPU fallback without a recovery reason");
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
  {
    require(t3k::NamStageTestAccess::queuedTailClassCorrect(),
            "Priming or reserve handoff was mislabeled as a queued GPU tail");
    t3k::Processor::GpuStatus tail{.requested = true, .latencySamples = 768};
    tail.gpuStages = tail.fallbackStages = tail.dropoutBlocks = 1;
    tail.a2QueuedGpuTail = true;
    require(describeGpuStatus(tail).starts_with("GPU + CPU fallback ·") &&
                describeGpuStatus(tail, t3k::GpuStatusDetail::Summary).starts_with("GPU + CPU fallback"),
            "A2 warming tail claimed CPU-only audio");
    tail.a2QueuedGpuTail = false;
    tail.a2CpuReserve = true;
    require(describeGpuStatus(tail).starts_with("CPU fallback ·") &&
                describeGpuStatus(tail, t3k::GpuStatusDetail::Summary).starts_with("CPU fallback"),
            "A2 reserve retained the warming GPU label");
  }
#endif
  status.addGpuStage({.selected_engine = GpuAudioEngine::Gpu}, {.gpu_blocks = 1});
  require(status.gpuActive() && describeGpuStatus(status).starts_with("GPU + CPU fallback ·"),
          "Mixed GPU and CPU transport selections were not reported");
  status.cpuStages = 1;
  status.latencySamples = 1536;
  status.gpuBlocks = status.fallbackBlocks = 22500;
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
  constexpr auto mixedFull = "GPU + CPU fallback · GPU blocks 22500 · Fallback 22500 · Missed GPU blocks 0 · CPU NAM 1 · +1536 samples (32.0 ms)";
  constexpr auto mixedSummary = "GPU + CPU fallback · Miss 0 · CPU 1 · +1536/32.0 ms";
  constexpr auto a2CpuSummary = "GPU + CPU fallback · Miss 0 · CPU 1 · A2 on CPU · +1536/32.0 ms";
  constexpr auto siblingSummary = "GPU audio · Miss 0 · CPU 2 · Model GPU failed · +384/8.0 ms";
  constexpr auto cpuFallbackSummary = "CPU fallback · Miss 0 · +384/8.0 ms";
  constexpr auto selectedFull = "GPU selected · GPU blocks 1 · Fallback 3 · Missed GPU blocks 0 · +384 samples (8.0 ms)";
  constexpr auto selectedSummary = "GPU selected · Miss 0 · +384/8.0 ms";
#else
  constexpr auto mixedFull = "GPU + CPU fallback · GPU blocks 22500 · Fallback 22500 · CPU NAM 1 · +1536 samples";
  constexpr auto mixedSummary = "GPU + CPU fallback · CPU NAM 1 · +1536 samples";
  constexpr auto a2CpuSummary = "GPU + CPU fallback · CPU NAM 1 · A2 on CPU · +1536 samples";
  constexpr auto siblingSummary = "GPU audio · CPU NAM 2 · Model GPU failed · +384 samples";
  constexpr auto cpuFallbackSummary = "CPU fallback · +384 samples";
  constexpr auto selectedFull = "GPU selected · GPU blocks 1 · Fallback 3 · +384 samples";
  constexpr auto selectedSummary = "GPU selected · +384 samples";
#endif
  require(describeGpuStatus(status) ==
              mixedFull &&
          describeGpuStatus(status, t3k::GpuStatusDetail::Summary) ==
              mixedSummary,
          "A compact footer lost the engine, CPU stages or latency, or changed the full counters");
  for (const bool requested : {false, true}) {
    t3k::Processor::GpuStatus guarded{.requested = requested, .cpuStages = 1};
    guarded.noteModel(t3k::GpuEligibility::Eligible, t3k::a1GpuSafetyReason);
    const std::string prefix = requested ? "CPU audio · GPU preferred · " : "CPU audio · ";
    require(!guarded.available && describeGpuStatus(guarded) == prefix + std::string(t3k::a1GpuSafetyReason),
            "A1 profile refusal was not retained in CPU and preferred status");
  }
  {
    t3k::Processor::GpuStatus mixed{.requested = true, .latencySamples = 384, .cpuStages = 1};
    mixed.addGpuStage({.selected_engine = GpuAudioEngine::Gpu}, {.gpu_blocks = 1});
    mixed.noteModel(t3k::GpuEligibility::Eligible, t3k::a1GpuSafetyReason);
    mixed.noteModel(t3k::GpuEligibility::A2, {});
    require(describeGpuStatus(mixed).find(t3k::a1GpuSafetyReason) != std::string::npos &&
                describeGpuStatus(mixed, t3k::GpuStatusDetail::Summary).find(t3k::a1GpuSafetyReason) !=
                    std::string::npos,
            "A1 profile refusal was lost in mixed A1-A2 status or summary");
  }
  using t3k::GpuEligibility;
  status.noteModel(GpuEligibility::A2, {});
  status.noteModel(GpuEligibility::Eligible, {});
  require(status.gpuEligibleStages == 1 && status.problem == t3k::gpuEligibilityText(GpuEligibility::A2) &&
          describeGpuStatus(status).find(status.problem) != std::string::npos &&
          describeGpuStatus(status, t3k::GpuStatusDetail::Summary) ==
              a2CpuSummary,
          "A CPU-only A2 stage lost its reason beside an active GPU stage");
  status = {.requested = true, .latencySamples = 384, .cpuStages = 1};
  status.addGpuStage({.selected_engine = GpuAudioEngine::Gpu}, {.gpu_blocks = 1});
  status.noteModel(GpuEligibility::Eligible, {});
  status.noteModel(GpuEligibility::Eligible, "GPU model preparation failed");
  require(status.available && status.gpuEligibleStages == 2 && status.problem == "GPU model preparation failed" &&
          describeGpuStatus(status).find(status.problem) != std::string::npos &&
          describeGpuStatus(status, t3k::GpuStatusDetail::Summary).find("Model GPU failed") != std::string::npos,
          "A provider failure was lost beside an active GPU stage");
  for (bool failedFirst : {false, true}) {
    t3k::Processor::GpuStatus triple{.requested = true, .latencySamples = 384, .cpuStages = 2};
    triple.addGpuStage({.selected_engine = GpuAudioEngine::Gpu}, {.gpu_blocks = 1});
    triple.noteModel(GpuEligibility::Eligible, {});
    if (failedFirst) triple.noteModel(GpuEligibility::Eligible, "GPU model preparation failed");
    triple.noteModel(GpuEligibility::A2, {});
    if (!failedFirst) triple.noteModel(GpuEligibility::Eligible, "GPU model preparation failed");
    require(triple.available && triple.problem == "GPU model preparation failed" &&
            describeGpuStatus(triple, t3k::GpuStatusDetail::Summary) ==
                siblingSummary,
            "A CPU-only sibling concealed a preparation failure next to a working A1");
  }
  for (auto modelReason : {GpuEligibility::NonWaveNet, GpuEligibility::UnsupportedShape,
                           GpuEligibility::UnsupportedRate}) {
    status = {.requested = true, .latencySamples = 384, .cpuStages = 1};
    status.addGpuStage({.selected_engine = GpuAudioEngine::Gpu}, {.gpu_blocks = 1});
    status.noteModel(GpuEligibility::Eligible, {});
    status.noteModel(modelReason, t3k::gpuEligibilityText(modelReason));
    const char* reason = modelReason == GpuEligibility::UnsupportedRate
        ? "Needs 48 kHz model" : "Unsupported model";
    require(describeGpuStatus(status).find(t3k::gpuEligibilityText(modelReason)) != std::string::npos &&
            describeGpuStatus(status, t3k::GpuStatusDetail::Summary).find(reason) != std::string::npos,
            "Mixed rig lost the model's CPU reason");
  }
  const GpuAudioStatus selected{.selected_engine = GpuAudioEngine::Gpu};
  const t3k::GpuNam::Delivery fallback{.cpu_fallback_blocks = 3};
  status = {.requested = true, .latencySamples = 384};
  status.addGpuStage({.selected_engine = GpuAudioEngine::Unknown}, fallback);
  require(!status.gpuActive() && describeGpuStatus(status).starts_with("Audio engine unknown ·"),
          "Cumulative fallback history replaced an unknown engine selection");
  status = {.requested = true, .latencySamples = 384};
  status.addGpuStage(selected, {});
  require(!status.gpuActive() && describeGpuStatus(status).starts_with("GPU ready ·"),
          "A priming GPU claimed audible delivery");
  status = {.requested = true, .latencySamples = 384};
  status.addGpuStage(selected, fallback);
  require(!status.gpuActive() && describeGpuStatus(status).starts_with("CPU fallback ·") &&
          describeGpuStatus(status, t3k::GpuStatusDetail::Summary) == cpuFallbackSummary,
          "Only CPU blocks were delivered but the footer did not report fallback");
  // The SDK can select GPU with either delivery order. Its totals do not
  // identify the last block and must not be presented as latest playback.
  for (const bool gpuFirst : {false, true}) {
    t3k::GpuNam::Delivery totals{};
    for (int block = 0; block < 4; ++block) {
      if (block == (gpuFirst ? 0 : 3)) ++totals.gpu_blocks;
      else ++totals.cpu_fallback_blocks;
      status = {.requested = true, .latencySamples = 384};
      status.addGpuStage(selected, totals);
    }
    require(status.gpuActive() &&
            describeGpuStatus(status) == selectedFull &&
            describeGpuStatus(status, t3k::GpuStatusDetail::Summary) == selectedSummary,
            "Mixed history was mistaken for the latest delivered block");
    status.addGpuStage(selected, fallback);
    require(describeGpuStatus(status).starts_with("GPU selected + CPU fallback ·"),
            "Mixed history falsely implied GPU delivery beside a fallback-only stage");
  }
  for (const bool olderFirst : {false, true}) {
    status = {.requested = true, .latencySamples = 768};
    const t3k::GpuNam::Delivery older{.gpu_blocks = 100};
    status.addGpuStage(selected, olderFirst ? older : fallback);
    status.addGpuStage(selected, olderFirst ? fallback : older);
    require(status.gpuActive() && status.activeGpuStages == 1 && status.fallbackStages == 1 &&
            status.gpuBlocks == 100 && status.fallbackBlocks == 3 &&
            describeGpuStatus(status).starts_with("GPU + CPU fallback ·"),
            "Older GPU deliveries hid the other stage's CPU-only startup");
    for (const auto engine : {GpuAudioEngine::Gpu, GpuAudioEngine::Cpu}) {
      status = {.requested = true, .latencySamples = 768};
      const auto addFallback = [&] {
        const t3k::GpuNam::Delivery past{.gpu_blocks = 100, .cpu_fallback_blocks = 3};
        status.addGpuStage({.selected_engine = engine}, engine == GpuAudioEngine::Gpu ? fallback : past);
      };
      if (olderFirst) addFallback();
      status.addGpuStage(selected, {});
      if (!olderFirst) addFallback();
      require(!status.gpuActive() && describeGpuStatus(status).starts_with("CPU fallback ·"),
              "A priming sibling falsely reported GPU delivery alongside fallback");
    }
  }
  std::cout << "A1 bypass/restore, retry, CPU waveform continuity and backend selection passed.\n";
}

// All three threads are alive when compared. Their thread-local addresses
// have distinct identities without relying on a thread-id hash.
std::uintptr_t threadToken() noexcept {
  static thread_local int token;
  return reinterpret_cast<std::uintptr_t>(&token);
}

struct ShadowProbe final : t3k::NamShadowObserver {
  using Access = t3k::NamStageTestAccess;
  t3k::NamStage* stage = nullptr;
  std::uintptr_t oldModel = 0;
  std::atomic<std::uintptr_t> processThread{0};
  std::atomic<bool> capturing{false}, hold{false}, entered{false}, completed{false};
  std::atomic<unsigned> processed{0};
  std::atomic<bool> released{false}, timedOut{false};
  bool validAtStart = false, validAtEnd = false;

  void prepare(t3k::NamStage& target, std::span<const uint8_t> bytes,
               t3k::GpuNam::ShadowPolicy policy, int maxFrames = t3k::GpuNam::blockSize) {
    stage = &target;
    oldModel = Access::model(target);
    Access::prepare(target, bytes, policy, *this, maxFrames);
    capturing.store(true); // Exclude prepare-time measurements and prewarming.
  }

  bool beforeProcess() noexcept override {
    if (!capturing.load()) return true;
    processThread.store(threadToken());
    if (!hold.load()) return true;
    entered.store(true);
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!released.load()) {
      if (std::chrono::steady_clock::now() >= limit) {
        timedOut.store(true);
        return false;
      }
      std::this_thread::yield();
    }
    return !hold.load() || validAtStart; // Never dereference a stale DSP during reload.
  }

  void resume() noexcept {
    hold.store(false);
    released.store(true);
  }

  void afterProcess() noexcept override {
    if (capturing.load()) ++processed;
    if (entered.load()) completed.store(true);
  }

  // The old GPU node's destructor releases the blocked callback. A timeout
  // fails the check even if reload subsequently completes.
  void startingTeardown() noexcept override {
    validAtStart = entered.load() && !completed.load() && Access::model(*stage) == oldModel;
    released.store(true);
  }

  // The kernel owner outlives the SDK node and runs after its worker joined.
  void finishedTeardown() noexcept override {
    validAtEnd = completed.load() && Access::model(*stage) == oldModel;
  }
};

void waitForShadow(auto ready) {
  // Wait between calls, never in the callback under test.
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!ready()) {
    require(std::chrono::steady_clock::now() < deadline, "Shadow worker did not reach the test barrier");
    std::this_thread::yield();
  }
}

void checkDoubleMissSignal(const std::vector<uint8_t>& bytes, unsigned frames, bool impulse) {
  using Access = t3k::NamStageTestAccess;
  constexpr unsigned q = t3k::GpuNam::blockSize, delay = t3k::GpuNam::latency;
  constexpr unsigned held = 7, firstGap = held * q + delay;
  constexpr unsigned strike = (held + 4) * q + 37;
  const auto signal = [impulse](unsigned sample) {
    if (impulse) return sample == strike ? .25f : 0.0f;
    return .08f * std::sin(sample * .025f);
  };
  const auto delayed = [&](unsigned i) { return i < delay ? 0.0f : signal(i - delay); };

  // Keep a fixed-quantum full-history control. For the reserve use an
  // independent prewarmed DSP with the same slice widths. Different matrix
  // shapes can shift the quiet output enough to mimic an early impulse.
  t3k::GpuRigProtection protection, control;
  // The settled reserve is compared at its own slice widths for the same reason.
  t3k::NamStage history, sliced, fresh, silent;
  for (auto* cpu : {&history, &sliced, &fresh, &silent}) {
    if (cpu == &silent && !impulse) continue;
    cpu->load(bytes);
    cpu->prepare(48000, q);
  }
  const auto historySamples = static_cast<unsigned>(Access::prewarm(history));
  // Four blocks are late. The reserve fades in on the first and out again on
  // the block after them. The shadow then plays until the reserve is exact.
  constexpr unsigned lateBlocks = 4;
  const unsigned warm = (historySamples + q - 1) / q;
  const unsigned end = firstGap + (warm + 16) * q;
  std::vector<float> full(end), settled(end), cold(end), quiet(end);
  const auto renderCpu = [&](t3k::NamStage& cpu, std::vector<float>& values,
                             unsigned start, unsigned stop, bool silence = false) {
    while (start < stop) {
      const unsigned size = std::min(q - start % q, stop - start);
      for (unsigned i = 0; i < size; ++i) cpu.input()[i] = silence ? 0.0f : delayed(start + i);
      std::copy_n(cpu.process(size, control), size, values.data() + start);
      start += size;
    }
  };
  renderCpu(history, full, delay, end);
  ShadowProbe probe;
  t3k::NamStage stage;
  stage.load(bytes);
  probe.prepare(stage, bytes, t3k::GpuNam::ShadowPolicy::Worker, 256);
  require(stage.latencySamples() == delay &&
              Access::shadowStatus(stage).shadow_mode == pulp::gpu_audio::GpuAudioShadowMode::Worker,
          "Expected a hardware GPU and a dedicated CPU shadow worker");
  require(Access::warmBlocks(stage) == warm, "The reserve warms for another time than its history");
  auto& reserve = Access::observeReserve(stage);
  float last = 0, join = 0, transition = 0, after = 0, peakError = 0, edge = 0;
  unsigned firstResponse = 0, lastMismatch = 0, maxCalls = 0, maxWork = 0;
  float alignmentError = 0;
  unsigned worstFrame = 0;
  bool resumed = false;
  for (unsigned start = 0; start < end;) {
    // At 127 frames the miss lands inside a callback. Later, a 256-frame
    // call starting off the quantum boundary requires exactly three slices.
    const unsigned size = frames == 127 && start >= firstGap + 5 * q ? 256u : frames;
    const unsigned count = std::min(size, end - start);
    const unsigned stop = start + count;
    if (start / q == held) probe.hold.store(true);
    if (!resumed && start >= firstGap + (lateBlocks - 1) * q) {
      probe.resume();
      waitForShadow([&] { return probe.completed.load() && probe.processed.load() >= start / q; });
      Access::pump(stage);
      resumed = true;
    }
    for (unsigned i = 0; i < count; ++i) stage.input()[i] = signal(start + i);
    const auto calls = reserve.calls, samples = reserve.samples;
    const auto* output = stage.process(count, protection);
    const auto due = std::max(start, firstGap);
    renderCpu(fresh, cold, due, stop);
    renderCpu(sliced, settled, std::max(start, delay), stop);
    if (impulse) renderCpu(silent, quiet, due, stop, true);
    const auto expectedWork = stop > due ? stop - due : 0u;
    const auto expectedCalls = expectedWork ? 1 + (stop - 1) / q - due / q : 0u;
    maxWork = std::max(maxWork, reserve.samples - samples);
    maxCalls = std::max(maxCalls, reserve.calls - calls);
    if (reserve.samples - samples != expectedWork || reserve.calls - calls != expectedCalls) {
      std::cerr << "frames=" << count << " start=" << start << " expected_work=" << expectedWork
                << " actual_work=" << reserve.samples - samples << " calls=" << reserve.calls - calls << '\n';
      throw std::runtime_error("Reserve did work outside the due callback slice");
    }
    for (unsigned i = 0; i < count; ++i) {
      const auto index = start + i;
      const float actual = static_cast<float>(output[i]);
      require(std::isfinite(actual) && stage.delayDry(signal(index)) == delayed(index),
              "Nonfinite output or shifted dry delay during protection");
      const auto error = std::abs(actual - full[index]);
      if (index < firstGap) {
        require(error < 1e-6f, "The shadow disagreed with a full-history CPU before protection");
      } else {
        const unsigned age = index - firstGap;
        if (!age) {
          edge = last;
          join = std::abs(actual - last);
        }
        const float t = static_cast<float>(age) / (q - 1);
        const auto joined = [&](float reserved, float shadow) {
          if (age < q) return std::lerp(edge, reserved, t * t * (3 - 2 * t));
          if (age < lateBlocks * q || age >= warm * q) return reserved;
          if (age >= (lateBlocks + 1) * q) return shadow;
          const float out = static_cast<float>(age % q) / (q - 1);
          return std::lerp(reserved, shadow, out * out * (3 - 2 * out));
        };
        const float aligned = joined(cold[index], full[index]);
        if (std::abs(actual - aligned) > alignmentError) {
          alignmentError = std::abs(actual - aligned);
          worstFrame = index;
        }
        if (age < q) transition = std::max(transition, std::abs(actual - last));
        if (age >= warm * q) after = std::max(after, std::abs(actual - settled[index]));
        if (error > 1e-6f) lastMismatch = age + 1;
        peakError = std::max(peakError, error);
        if (impulse && !firstResponse && std::abs(actual - joined(quiet[index], quiet[index])) > 1e-6f)
          firstResponse = index;
      }
      last = actual;
    }
    const auto submitted = stop / q;
    if (submitted <= held) waitForShadow([&] { return probe.processed.load() >= submitted; });
    if (submitted == held + 1) waitForShadow([&] { return probe.entered.load(); });
    if (resumed) waitForShadow([&] { return probe.processed.load() >= std::min(submitted, held + delay / q + warm - 1); });
    const auto shadow = Access::shadowStatus(stage);
    const auto status = stage.gpuTransportStatus();
    const auto delivery = stage.gpuDelivery();
    // Quantum boundaries since the first late block was found.
    const auto found = stop < firstGap ? 0u : (stop - firstGap) / q + 1;
    const auto misses = std::min(found, lateBlocks);
    const auto substitutions = (stop + q < delay ? 0u : std::min(held, (stop + q - delay) / q)) +
                               std::min(found - misses, warm - lateBlocks);
    const auto protectedBlocks = found - std::min(found, warm + 1);
    require(!delivery.gpu_blocks && delivery.cpu_fallback_blocks == substitutions &&
                status.fallback_blocks == substitutions && status.shadow_double_miss_blocks == misses &&
                shadow.shadow_delivered_blocks == substitutions && shadow.shadow_double_miss_blocks == misses &&
                protection.dropouts.load() == misses && Access::reserveSelected(stage) == (found > warm) &&
                protection.protectedCpuBlocks.load() == protectedBlocks,
            "Early reserve use, missed dropout, false CPU receipt or automatic GPU return");
    start = stop;
  }
  std::cout << "frames=" << frames << " signal=" << (impulse ? "impulse" : "sine")
            << " shadow=" << stage.gpuDelivery().cpu_fallback_blocks << " dropouts=" << protection.dropouts.load()
            << " protected_cpu=" << protection.protectedCpuBlocks.load()
            << " max_callback_work=" << maxWork << " max_calls=" << maxCalls << " max_slice=" << reserve.maxSlice
            << " join=" << join << " fade_max_step=" << transition << " peak_history_error=" << peakError
            << " converged_samples=" << lastMismatch << " history_samples=" << historySamples
            << " settled_peak_error=" << after << " aligned_peak_error=" << alignmentError
            << " aligned_worst_frame=" << worstFrame;
  if (impulse) std::cout << " impulse_input=" << strike << " response=" << firstResponse;
  std::cout << '\n';
  require(alignmentError < 1e-6f, "Reserve output lost the model timeline");
  require(maxCalls == (frames == 127 ? 3u : 1u) && maxWork == (frames == 127 ? 256u : frames) &&
              reserve.maxSlice <= q, "Did not exercise the maximum reserve work per callback");
  require(!probe.timedOut.load() && after <= 1e-6f && join == 0.0f && peakError < .2f && transition < .1f,
          "Timed-out worker, discontinuity or failure to recover full CPU history");
  require(!impulse || firstResponse == strike + delay, "A delayed impulse arrived at the wrong position");
}

// The GPU plays on while the shadow worker is held until the SDK's own queue
// drops inputs. One late GPU block then gets a shadow without its history, long
// after the worker has caught up. Only the SDK's drop counter can tell. The
// stage must report it, bridge it on the reserve and play its GPU again.
void checkRealShadowDrops(const std::vector<uint8_t>& bytes) {
  using Access = t3k::NamStageTestAccess;
  constexpr unsigned q = t3k::GpuNam::blockSize, delay = t3k::GpuNam::latency, lead = delay / q - 1;
  constexpr unsigned hold = 40, drops = 8, full = hold + Access::shadowQueue;
  constexpr unsigned back = full + drops, late = back + 6;
  t3k::GpuRigProtection protection, control;
  t3k::NamStage history, stage;
  history.load(bytes);
  history.prepare(48000, q);
  ShadowProbe probe;
  stage.load(bytes);
  probe.prepare(stage, bytes, t3k::GpuNam::ShadowPolicy::Worker);
  require(stage.latencySamples() == delay, "Expected a hardware GPU");
  const unsigned warm = Access::warmBlocks(stage);
  require(late < back + warm, "The shadow was complete again before the late block");
  const auto signal = [](unsigned i) { return .08f * std::sin(i * .025f); };
  float exact = 0, bridged = 0;
  for (unsigned block = 0; block < late + warm + 10; ++block) {
    if (block == hold) probe.hold.store(true);
    if (block == back) {
      require(Access::shadowInputDrops(stage) == drops, "The SDK's shadow queue did not overflow");
      probe.resume();
      waitForShadow([&] { return probe.processed.load() == full; });
    }
    for (unsigned i = 0; i < q; ++i) {
      stage.input()[i] = signal(block * q + i);
      history.input()[i] = block * q + i < delay ? 0.0f : signal(block * q + i - delay);
    }
    const auto* output = stage.process(q, protection);
    const auto* expected = block * q < delay ? nullptr : history.process(q, control);
    float error = 0;
    for (unsigned i = 0; i < q; ++i)
      error = std::max(error, std::abs(static_cast<float>(output[i] - (expected ? expected[i] : 0))));
    auto& peak = block == late + 1 || block == late + 2 ? bridged : exact;
    peak = std::max(peak, error);
    if (block < late + warm) {
      // Finish this block on both processors before the next callback, except
      // for the GPU block that is due at the late position.
      const bool lost = block >= late;
      if (block < late - lead || lost)
        waitForShadow([&] { Access::pump(stage); return stage.gpuTransportStatus().produced_blocks >= block + 1 - lost; });
      if (block < hold || block >= back)
        waitForShadow([&] { return probe.processed.load() == block + 1 - (block < hold ? 0 : drops); });
    }
    const auto delivery = stage.gpuDelivery();
    require(protection.dropouts.load() == (block >= late) && delivery.cpu_fallback_blocks == (block >= late) &&
                Access::shadowInputDrops(stage) == (block < full ? 0 : std::min(drops, block + 1 - full)),
            "A shadow that lost real inputs was played as exact, or a dropout was counted twice");
  }
  std::cout << "real_shadow_drops=" << drops << " dropouts=" << protection.dropouts.load() << " gpu=" << stage.gpuDelivery().gpu_blocks
            << " exact_error=" << exact << " bridged_error=" << bridged << '\n';
  require(!probe.timedOut.load() && exact < 2e-5f && Access::reserveSelected(stage), "A block outside the bridge was not exact");
}

void checkDoubleMissRig(const std::vector<uint8_t>& bytes, unsigned stages, unsigned culprit) {
  using Access = t3k::NamStageTestAccess;
  using Policy = t3k::GpuNam::ShadowPolicy;
  constexpr unsigned quantum = t3k::GpuNam::blockSize;
  constexpr unsigned latency = t3k::GpuNam::latency / quantum;
  std::array<ShadowProbe, 2> probes; // Outlive the host and all retired rigs.
  pulp::format::HeadlessHost host(createTone3000);
  auto& processor = static_cast<t3k::Processor&>(*host.processor());
  for (unsigned i = 0; i < stages; ++i) processor.loadCatalogAsset(bytes, true, i != 0);
  processor.setGpuRequested(true);
  host.prepare(48000, quantum, 2, 2);
  const auto state = host.save_state();
  const auto delay = static_cast<int>(stages * t3k::GpuNam::latency);
  require(processor.latency_samples() == delay && processor.gpuStatus().gpuStages == stages,
          "Expected prepared GPU stages in the double miss rig");
  for (unsigned i = 0; i < stages; ++i) {
    auto& stage = Access::stage(processor, i);
    probes[i].prepare(stage, bytes, i == culprit ? Policy::Worker : Policy::Inline);
    require(stage.latencySamples() == t3k::GpuNam::latency, "Test shadow did not prepare");
  }
  auto& held = probes[culprit];
  held.hold.store(true);
  pulp::audio::Buffer<float> input(2, quantum), output(2, quantum);
  const auto inView = std::as_const(input).view();
  auto outView = output.view();
  unsigned block = 0;
  auto render = [&] {
    for (unsigned i = 0; i < quantum; ++i)
      input.channel(0)[i] = input.channel(1)[i] = .08f * std::sin((quantum * block + i) * .025f);
    host.process(outView, inView);
    ++block;
    float peak = 0;
    for (const float sample : output.channel(0)) {
      require(std::isfinite(sample), "Nonfinite output in the protected rig");
      peak = std::max(peak, std::abs(sample));
    }
    return peak;
  };
  // In serial playback each downstream stage waits for real upstream inputs.
  // A healthy inline sibling before the failing stage keeps its own shadow
  // until its reserve is exact. A sibling after it must never submit.
  const unsigned trip = (culprit + 1) * latency;
  while (block < trip) {
    require(render() == 0, "Protection changed startup padding");
    if (block == culprit * latency + 1) waitForShadow([&] { return held.entered.load(); });
    const auto status = processor.gpuStatus();
    require(status.dropoutBlocks == (block == trip) && !status.protectedCpuBlocks,
            "The first missed block was reported late or counted as CPU delivery");
  }
  const auto lost = processor.gpuStatus();
  require(lost.requested && !lost.available && !lost.gpuActive() && !lost.gpuBlocks &&
              lost.fallbackBlocks == (culprit ? trip - latency + 1 : 0) &&
              lost.latencySamples == delay && lost.fallbackStages == stages &&
              describeGpuStatus(lost, t3k::GpuStatusDetail::Summary).starts_with("Dropout") &&
              describeGpuStatus(lost).find("Protected CPU 0") != std::string::npos &&
              host.save_state() == state,
          "Dropout status, CPU accounting, PDC or serialized GPU intent changed");
  held.resume();
  waitForShadow([&] { return held.completed.load(); });
  while (block < stages * latency) require(render() == 0, "A downstream reserve lost startup padding");
  const unsigned warm = culprit ? Access::warmBlocks(Access::stage(processor, 0)) : 0;
  for (unsigned i = 0; i < warm + 5; ++i) {
    require(render() > 1e-6f, "Silent rig under protection");
    if (culprit)
      require(Access::reserveSelected(Access::stage(processor, 0)) == (i >= warm),
              "A healthy sibling left its shadow before the reserve was exact, or stayed too long");
  }
  for (unsigned i = 0; i < stages; ++i)
    require(Access::reserveSelected(Access::stage(processor, i)), "A sibling never reached delayed CPU");
  auto settings = processor.blockSettings(0).value();
  settings.output = .45f;
  require(processor.setBlockSettings(0, settings) && render() > 1e-6f, "A gain edit interrupted the rig");
  const auto edited = processor.gpuStatus();
  require(!held.timedOut.load() && edited.dropoutBlocks == 1 && edited.latencySamples == delay &&
              edited.protectedCpuBlocks >= 5 * stages && !edited.gpuBlocks &&
              edited.fallbackBlocks == lost.fallbackBlocks + warm && !edited.gpuActive() && !edited.available,
          "An edit rearmed GPU dispatch, lost the latch or changed the delay");
  {
    using namespace pulp::gpu_audio;
    ScopedGpuAudioForce refusal(GpuAudioForce::Unavailable);
    require(refusal.engaged(), "Could not force GPU refusal during protected replacement");
    const auto previous = Access::model(Access::stage(processor, 0));
    require(host.load_state(state), "Could not restore a protected rig under provider refusal");
    const auto refused = processor.gpuStatus();
    require(previous != Access::model(Access::stage(processor, 0)),
            "The protected replacement reused the old DSP");
    require(refused.requested && !refused.available && refused.latencySamples == delay &&
                processor.latency_samples() == delay && refused.dropoutBlocks == 1 &&
                !refused.gpuActive() && !refused.gpuBlocks && !refused.fallbackBlocks,
            "A refused protected replacement lost its 384-sample CPU delay");
    for (unsigned i = 0; i < stages; ++i)
      require(Access::reserveOnly(Access::stage(processor, i)),
              "A protected stage borrowed the worker DSP or prepared the provider");
    // A live state restore preserves the output high-pass history. During
    // priming the only audible signal must be its unforced decay.
    auto [tail, decay, gain] = Access::dcTail(processor);
    for (unsigned i = 0; i < stages * latency; ++i) {
      render();
      require(Access::silentOutput(Access::stage(processor, stages - 1)),
              "A protected replacement emitted model output before its PDC");
      for (const auto sample : output.channel(0)) {
        require(std::abs(sample - tail * gain) < 1e-7f,
                "A protected replacement leaked new audio during its delay");
        tail *= decay;
      }
      if (i < latency)
        require(processor.gpuStatus().protectedCpuBlocks == refused.protectedCpuBlocks,
                "Startup padding was counted as protected CPU delivery");
    }
    render();
    require(!Access::silentOutput(Access::stage(processor, stages - 1)),
            "A refused protected replacement stayed silent after startup");
    for (unsigned i = 0; i < stages; ++i)
      require(Access::reserveSelected(Access::stage(processor, i)),
              "A refused protected replacement did not select delayed CPU");
    const auto playing = processor.gpuStatus();
    require(!playing.gpuActive() && !playing.gpuBlocks && !playing.fallbackBlocks &&
                playing.protectedCpuBlocks > refused.protectedCpuBlocks &&
                playing.dropoutBlocks == 1 && playing.latencySamples == delay &&
                host.save_state() == state,
            "Restored CPU delivery changed state, counted GPU work or reset dropout protection");
  }
  require(host.load_state(state), "Failed to restore a protected rig");
  for (unsigned i = 0; i < stages; ++i)
    require(Access::reserveOnly(Access::stage(processor, i)),
            "Restoring a provider rearmed GPU delivery before host prepare");
  for (unsigned i = 0; i < stages * latency; ++i) render();
  require(render() > 1e-6f, "A restored protected rig stayed silent");
  const auto restored = processor.gpuStatus();
  require(restored.dropoutBlocks == 1 && restored.protectedCpuBlocks > edited.protectedCpuBlocks &&
              !restored.gpuBlocks && !restored.fallbackBlocks && !restored.gpuActive() &&
              restored.latencySamples == delay, "A replacement rig lost protection");
  host.prepare(48000, quantum, 2, 2);
  const auto reset = processor.gpuStatus();
  require(reset.requested && reset.available && !reset.dropoutBlocks && !reset.protectedCpuBlocks &&
              !reset.fallbackBlocks && reset.gpuStages == stages && reset.latencySamples == delay,
          "A new host prepare did not reset the latch");
  std::cout << "rig_stages=" << stages << " failed_stage=" << culprit << " trip_quantum=" << trip
            << " pdc=" << delay << " shadow=" << lost.fallbackBlocks << " dropouts=" << lost.dropoutBlocks
            << " protected_after_edit=" << edited.protectedCpuBlocks
            << " refusal_pdc=1 dc_tail_only=1 protected_after_restore=" << restored.protectedCpuBlocks << " reset=1\n";
}

void checkSilentShadow(const std::vector<uint8_t>& bytes) {
  // A legitimately silent substitution must not trip the guard.
  auto model = nlohmann::json::parse(bytes.begin(), bytes.end());
  for (auto& weight : model["weights"]) weight = 0.0;
  model["weights"].back() = 1.0;
  const auto document = model.dump();
  const std::vector<uint8_t> silent(document.begin(), document.end());
  ShadowProbe probe;
  t3k::NamStage stage;
  t3k::GpuRigProtection protection;
  stage.load(silent);
  probe.prepare(stage, silent, t3k::GpuNam::ShadowPolicy::Worker);
  require(stage.latencySamples() == t3k::GpuNam::latency, "Silent A1 fixture was not prepared");
  for (unsigned block = 0; block < 8; ++block) {
    std::fill_n(stage.input(), t3k::GpuNam::blockSize, .25f);
    const auto* out = stage.process(t3k::GpuNam::blockSize, protection);
    require(std::all_of(out, out + t3k::GpuNam::blockSize, [](auto x) { return x == 0.0; }),
            "Silent CPU substitution was not silent");
    waitForShadow([&] { return probe.processed.load() > block; });
  }
  require(!protection.dropouts.load() && !protection.protectedCpuBlocks.load() &&
              !t3k::NamStageTestAccess::reserveSelected(stage) && stage.gpuDelivery().cpu_fallback_blocks == 6,
          "A valid silent shadow output activated the reserve");
  // During an invalid position the node may pop a valid worker result,
  // which the transport then discards. Do not count that result as heard.
  t3k::NamStageTestAccess::rejectShortView(stage, protection);
  require(protection.dropouts.load() == 1 && stage.gpuDelivery().cpu_fallback_blocks == 6 &&
              stage.gpuTransportStatus().fallback_blocks == 6,
          "A rejected view incorrectly counted the stand-in as delivered");
  std::cout << "Six valid silent CPU substitutions, then one rejected callback dropout.\n";
}

void checkRejectedView(const std::vector<uint8_t>& bytes) {
  using Access = t3k::NamStageTestAccess;
  constexpr unsigned quantum = t3k::GpuNam::blockSize;
  ShadowProbe probe;
  t3k::NamStage stage;
  t3k::GpuRigProtection protection;
  stage.load(bytes);
  probe.prepare(stage, bytes, t3k::GpuNam::ShadowPolicy::Worker);
  require(stage.latencySamples() == t3k::GpuNam::latency && Access::checkAccessor(stage),
          "The callback counter did not identify the first double miss");
  auto& reserve = Access::observeReserve(stage);
  Access::rejectShortView(stage, protection);
  require(protection.dropouts.load() == 1 && !stage.gpuDelivery().cpu_fallback_blocks &&
              !protection.protectedCpuBlocks.load() && !reserve.calls,
          "A rejected startup callback was not counted before priming returned");
  for (unsigned i = 0; i < 7; ++i) {
    std::fill_n(stage.input(), quantum, .08f);
    stage.process(quantum, protection);
    require(reserve.calls == (i < 2 ? 0u : i - 1), "A reserve processed startup padding");
  }
  require(protection.dropouts.load() == 1 && protection.protectedCpuBlocks.load() == 5 &&
              !stage.gpuDelivery().gpu_blocks && !stage.gpuDelivery().cpu_fallback_blocks,
          "A rejected view did not preserve startup delay and latch protection");
  reserve.injectNonfinite = true;
  for (int half = 0; half < 2; ++half) {
    const auto* output = stage.process(quantum / 2, protection);
    require(protection.dropouts.load() == 2 && protection.protectedCpuBlocks.load() == 5 &&
                std::all_of(output, output + quantum / 2, [](auto x) { return x == 0.0; }),
            "A failed reserve slice escaped or double-counted its quantum");
  }
  reserve.injectNonfinite = false;
  stage.process(quantum, protection);
  require(protection.dropouts.load() == 2 && protection.protectedCpuBlocks.load() == 6,
          "A later healthy CPU block did not resume on the protected timeline");
  Access::injectNonfiniteFadeSeed(stage);
  std::fill_n(stage.input(), quantum, .08f);
  const auto* faded = stage.process(quantum, protection);
  require(std::all_of(faded, faded + quantum, [](float sample) { return std::isfinite(sample); }),
          "A nonfinite live sample escaped the recovery fade");
  std::cout << "Rejected priming and two failed reserve slices counted as two distinct dropouts.\n";
}

void checkGpuDoubleMiss(const std::filesystem::path& model) {
  std::ifstream file(model, std::ios::binary);
  const std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(file), {}};
  require(!bytes.empty(), "Missing GPU double miss fixture");
  for (const unsigned frames : {32u, 64u, 128u, 127u}) {
    checkDoubleMissSignal(bytes, frames, false);
    checkDoubleMissSignal(bytes, frames, true);
  }
  checkRealShadowDrops(bytes);
  checkSilentShadow(bytes);
  checkDoubleMissRig(bytes, 1, 0);
  checkRejectedView(bytes);
  checkDoubleMissRig(bytes, 2, 0);
  checkDoubleMissRig(bytes, 2, 1);
}

void checkGpuStageReload(const std::filesystem::path& model) {
  std::ifstream file(model, std::ios::binary | std::ios::ate);
  require(file.good(), "Could not open the GPU reload model fixture");
  const auto size = file.tellg();
  require(size > 0, "The GPU reload model fixture is empty");
  file.seekg(0);
  std::vector<uint8_t> bytes(static_cast<std::size_t>(size));
  require(static_cast<bool>(file.read(reinterpret_cast<char*>(bytes.data()), size)),
          "Could not read the GPU reload model fixture");

  t3k::GpuRigProtection protection;
  const auto renderBlock = [&](t3k::NamStage& stage, float phase) {
    auto* input = stage.input();
    for (unsigned i = 0; i < renderBlockFrames; ++i)
      input[i] = static_cast<float>(0.08 * std::sin(phase + i * 0.025));
    const auto* output = stage.process(renderBlockFrames, protection);
    require(std::all_of(output, output + renderBlockFrames,
                        [](float value) { return std::isfinite(value); }),
            "GPU reload fixture produced nonfinite audio");
    return std::any_of(output, output + renderBlockFrames,
                       [](float value) { return std::abs(value) > 1e-6f; });
  };

  using Access = t3k::NamStageTestAccess;
  using Policy = t3k::GpuNam::ShadowPolicy;
  using Mode = pulp::gpu_audio::GpuAudioShadowMode;
  const auto audioThread = threadToken();
  for (auto policy : {Policy::Worker, Policy::Inline}) {
    protection.reset();
    const bool worker = policy == Policy::Worker;
    ShadowProbe probe; // Outlives the node, including on failure.
    t3k::NamStage stage;
    stage.load(bytes);
    probe.prepare(stage, bytes, policy);
    require(stage.latencySamples() == t3k::GpuNam::latency &&
                stage.gpuTransportStatus().shadow_mode == (worker ? Mode::Worker : Mode::Inline),
            "GPU reload fixture did not prepare the requested shadow mode");

    bool rejected = false;
    try {
      stage.load(std::array<uint8_t, 1>{'{'});
    } catch (const nlohmann::json::parse_error&) {
      rejected = true;
    }
    require(rejected && stage.active() && stage.gpuEligibility() == t3k::GpuEligibility::Eligible &&
                Access::model(stage) == probe.oldModel &&
                stage.latencySamples() == t3k::GpuNam::latency && !probe.released.load(),
            "A rejected reload changed the prepared GPU stage");

    // Name the transport thread by driving the SDK's public pump ourselves.
    // Production mode with the SDK-owned worker is exercised after reload.
    std::atomic<std::uintptr_t> pumpThread{0};
    std::jthread pump([&](std::stop_token stop) {
      while (!stop.stop_requested()) {
        Access::pump(stage);
        pumpThread.store(threadToken());
        std::this_thread::yield();
      }
    });
    for (unsigned block = 0; block < 8; ++block) {
      renderBlock(stage, block * 0.025f);
      std::this_thread::sleep_for(std::chrono::milliseconds(4));
    }
    const auto shadow = probe.processThread.load();
    const auto transport = pumpThread.load();
    require(transport && transport != audioThread && shadow && shadow != transport &&
                (worker ? shadow != audioThread : shadow == audioThread),
            "CPU shadow executed on the wrong audio, transport or neural thread");
    if (!worker) continue;

    probe.hold.store(true);
    for (unsigned block = 0; block < 32 && !probe.entered.load(); ++block) {
      renderBlock(stage, 2.0f + block * 0.025f);
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    require(probe.entered.load() && probe.processThread.load() == shadow,
            "Did not capture a live callback on the identified neural worker");
    pump.request_stop();
    pump.join();
    stage.load(bytes);
    require(!probe.timedOut.load() && probe.validAtStart && probe.validAtEnd &&
                Access::model(stage) != probe.oldModel && !stage.active() && !stage.latencySamples(),
            "Old DSP did not survive teardown from the held callback through the worker join");

    stage.prepare(48000, renderBlockFrames, 0.0f, bytes);
    protection.reset();
    bool audible = false;
    for (unsigned block = 0; block < 16; ++block) {
      audible |= renderBlock(stage, 4.0f + block * 0.025f);
      std::this_thread::sleep_for(std::chrono::milliseconds(4));
    }
    require(audible && stage.gpuTransportStatus().shadow_mode == Mode::Worker &&
                stage.gpuDelivery().gpu_blocks > 0,
            "Reloaded production stage did not restore worker mode and deliver GPU audio");
  }
  std::cout << "GPU NamStage reload and Worker-versus-Inline shadow dispatch passed.\n";
}

// Paced hardware transition check. This proves delivery and CPU opt-out only.
void checkGpuOptOut(const std::filesystem::path& model) {
  using namespace pulp::format;
  const auto play = [](HeadlessHost& host, bool paced) {
    ProcessContext context;
    context.process_mode = ProcessMode::Realtime;
    context.render_speed_hint = RenderSpeedHint::Realtime;
    auto samples = renderBlocks([&](auto& out, const auto& in) {
      host.process(out, in, context);
      if (paced) std::this_thread::sleep_for(std::chrono::milliseconds(4));
    });
    require(std::ranges::all_of(samples, [](float x) { return std::isfinite(x); }) &&
            std::ranges::any_of(samples, [](float x) { return std::abs(x) > 1e-6f; }),
            "GPU opt-out check rendered nonfinite or silent audio");
    return samples;
  };
  const auto prime = [&](HeadlessHost& host) {
    auto& processor = static_cast<t3k::Processor&>(*host.processor());
    processor.loadModel(model);
    processor.setGpuRequested(true);
    host.prepare(48000, renderBlockFrames, 2, 2);
    const auto playback = play(host, true);
    const auto status = processor.gpuStatus();
    require(status.requested && status.available && status.gpuActive() && status.gpuStages == 1 &&
            !status.cpuStages && status.gpuBlocks == renderInputBlocks - 2 && !status.fallbackBlocks &&
            status.recovery == pulp::gpu_audio::GpuAudioRecoveryReason::None &&
            status.latencySamples == 384 && processor.latency_samples() == 384 &&
            status.workerShadowStages == 1 && !status.a2RealtimeWorkers && !status.a2FallbackWorkers,
            "GPU opt-out requires uninterrupted 48 kHz A1 hardware delivery, a worker shadow and 384 samples of PDC");
    return playback;
  };
  const auto checkCpu = [](const t3k::Processor& processor, bool bypass = false) {
    const auto status = processor.gpuStatus();
    require(!status.requested && status.available == !bypass && !status.gpuStages && !status.gpuActive() &&
            status.cpuStages == (bypass ? 0u : 1u) && !status.gpuBlocks && !status.completedBlocks &&
            !status.fallbackBlocks && !status.latencySamples && !processor.latency_samples(),
            "GPU opt-out retained a worker, preference, counter or delay, or lost the CPU model");
  };
  {
    HeadlessHost swapped(createTone3000);
    auto& p = static_cast<t3k::Processor&>(*swapped.processor());
    swapped.prepare(48000, renderBlockFrames, 2, 2);
    p.loadModel(model);
    checkCpu(p);
    p.setGpuRequested(true);
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
    require(p.gpuStatus().pendingGpuSwitch && !p.gpuStatus().gpuStages && !p.latency_samples(),
            "A1 opt-in did not defer a playing CPU stage");
    swapped.release();
    swapped.prepare(48000, renderBlockFrames, 2, 2);
#endif
    require(p.gpuStatus().requested && p.gpuStatus().gpuStages == 1 && p.latency_samples() == 384,
            "An eligible model did not switch to GPU after an explicit request");
    constexpr std::string_view linear = R"({"version":"0.5.0","architecture":"Linear","sample_rate":48000,
        "config":{"receptive_field":1,"bias":false},"weights":[0.5]})";
    p.loadCatalogAsset({linear.begin(), linear.end()}, true, false);
    const auto cpu = p.gpuStatus();
    require(cpu.requested && !cpu.available && !cpu.gpuStages && cpu.cpuStages == 1 &&
            !p.latency_samples() && cpu.problem == t3k::gpuEligibilityText(t3k::GpuEligibility::NonWaveNet),
            "Replacing an A1 with Linear lost its CPU explanation or retained GPU latency");
    play(swapped, false);
    p.loadModel(model);
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
    swapped.release();
    swapped.prepare(48000, renderBlockFrames, 2, 2);
#endif
    require(p.gpuStatus().requested && p.gpuStatus().gpuStages == 1 && p.latency_samples() == 384,
            "Returning to an eligible model lost the explicit GPU preference");
  }
  HeadlessHost live(createTone3000), control(createTone3000), bypass(createTone3000);
  checkGpuStageReload(model);
  const auto playback = prime(live);
  // The output DC blocker retains its history across edits. Match that history
  // before reloading an independent CPU model and building the bypass control.
  for (auto* host : {&control, &bypass}) {
    require(prime(*host) == playback, "GPU opt-out controls started with different playback history");
    auto& ref = static_cast<t3k::Processor&>(*host->processor());
    ref.clearBlocks();
    ref.setGpuRequested(false);
    if (host == &control) ref.loadModel(model);
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
    host->release();
    host->prepare(48000, renderBlockFrames, 2, 2);
#endif
    checkCpu(ref, host == &bypass);
  }
  auto& processor = static_cast<t3k::Processor&>(*live.processor());
  processor.setGpuRequested(false);
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
  require(processor.gpuStatus().pendingGpuSwitch && processor.latency_samples() == 384,
          "A1 opt-out changed the playing GPU path before host prepare");
  live.release();
  live.prepare(48000, renderBlockFrames, 2, 2);
#endif
  checkCpu(processor);
  const auto switched = play(live, false);
  checkCpu(processor);
  require(switched == play(control, false) && switched != play(bypass, false),
          "GPU opt-out audio differed from the matched CPU model or was indistinguishable from bypass");
  std::cout << "A1 GPU opt-out: " << renderInputBlocks - 2 << " delivered, no fallback, PDC 384 to 0, "
            << switched.size() << " CPU samples matched and differed from bypass.\n";
}

void checkChainHistory(const std::filesystem::path& model, const std::filesystem::path& cabinet) {
  pulp::format::HeadlessHost host(createTone3000);
  auto& processor = static_cast<t3k::Processor&>(*host.processor());
  host.prepare(48000, 128, 2, 2);
  require(!processor.undoChain() && !processor.redoChain(), "Empty chain exposed a history action");
  processor.loadModel(model);
  processor.loadCabinet(cabinet);
  const auto ordered = processor.serialize_plugin_state();
  require(processor.moveBlock(1, 0), "Could not reorder the history fixture");
  const auto reordered = processor.serialize_plugin_state();
  require(ordered != reordered, "Reordering did not change the history fixture");
  require(processor.undoChain() && processor.serialize_plugin_state() == ordered,
          "Undo did not restore the previous order");
  require(processor.redoChain() && processor.serialize_plugin_state() == reordered,
          "Redo did not restore the edited order");

  auto settings = *processor.blockSettings(0);
  settings.output = 0.35f;
  require(processor.setBlockSettings(0, settings), "Could not start the cabinet gain gesture");
  settings.output = 0.25f;
  require(processor.setBlockSettings(0, settings), "Could not edit cabinet gain");
  const auto edited = processor.serialize_plugin_state();
  require(processor.undoChain() && processor.serialize_plugin_state() == reordered,
          "Undo did not restore the cabinet gain");
  require(processor.redoChain() && processor.serialize_plugin_state() == edited,
          "Redo did not restore the cabinet gain");
  processor.clearBlocks();
  require(processor.blockCount() == 0 && processor.undoChain() &&
              processor.serialize_plugin_state() == edited,
          "Undo did not restore the cleared chain");
  require(processor.removeBlock(0) && !processor.redoChain(), "A new edit left a stale redo entry");

  require(processor.deserialize_plugin_state(ordered) && !processor.undoChain() && !processor.redoChain(),
          "A host restore did not reset chain history");
  std::cout << "Chain history restored block order, settings and removed assets, and reset on host restore.\n";
}

void checkRestoreFade() {
  pulp::format::HeadlessHost clean(createTone3000), restored(createTone3000);
  clean.state().set_value(t3k::gateEnabledId, 0.0f);
  clean.state().set_value(t3k::toneEnabledId, 0.0f);
  require(restored.load_state(clean.save_state()), "Could not restore the empty rig for the fade check");
  clean.prepare(48000, 128, 2, 2);
  restored.prepare(48000, 128, 2, 2);
  const auto playing = render(clean);
  const auto fading = render(restored);
  for (std::size_t i = 0; i < playing.size(); ++i) {
    const auto frame = (i / 256) * 128 + i % 128;
    const float gain = std::min(1.0f, static_cast<float>(frame + 1) / 1200.0f);
    require(std::abs(fading[i] - playing[i] * gain) < 1e-6f,
            "Restored audio did not follow the 25 ms startup fade");
  }
}

void checkRestoreFadeRateChanges() {
  using pulp::format::HeadlessHost;
  pulp::audio::Buffer<float> silence(2, renderBlockFrames), scratch(2, renderBlockFrames);
  silence.clear();
  const auto in = std::as_const(silence).view();
  auto out = scratch.view();
  for (const int rate : {44100, 48000, 96000}) {
    HeadlessHost clean(createTone3000);
    clean.state().set_value(t3k::gateEnabledId, 0.0f);
    clean.state().set_value(t3k::toneEnabledId, 0.0f);
    const auto state = clean.save_state();
    clean.prepare(rate, renderBlockFrames, 2, 2);
    const auto reference = render(clean);
    require(std::ranges::any_of(std::span(reference).first(renderBlockFrames),
                                [](float sample) { return std::abs(sample) > .01f; }),
            "Restore fade reference was silent during startup");
    for (const int previousRate : {96000, 48000, 44100}) {
      // Exercise no restore, a pending restore, a partial fade, and a completed fade.
      for (const auto& [restore, blocks] : {std::pair{false, 1}, std::pair{true, 0},
                                           std::pair{true, 1}, std::pair{true, 20}}) {
        HeadlessHost host(createTone3000);
        host.state().set_value(t3k::gateEnabledId, 0.0f);
        host.state().set_value(t3k::toneEnabledId, 0.0f);
        if (restore) require(host.load_state(state), "Could not restore the fade fixture");
        host.prepare(previousRate, renderBlockFrames, 2, 2);
        for (int block = 0; block < blocks; ++block) host.process(out, in);
        host.prepare(rate, renderBlockFrames, 2, 2);
        const auto audio = render(host);
        // A 25 ms fade spans floor(rate / 40) frames. Changing rates can
        // quantize its progress by at most half a frame at the new rate.
        const double fadeFrames = rate / 40;
        const double progress = restore
            ? static_cast<double>(blocks * renderBlockFrames) / (previousRate / 40) : 1.0;
        const double rounding = previousRate != rate && progress > 0 && progress < 1
            ? 0.5 / fadeFrames : 0.0;
        double peakError = 0.0;
        for (std::size_t i = 0; i < audio.size(); ++i) {
          const auto frame = i / (2 * renderBlockFrames) * renderBlockFrames + i % renderBlockFrames;
          const double gain = std::min(1.0, progress + (frame + 1) / fadeFrames);
          const double error = std::abs(audio[i] - reference[i] * gain);
          require(std::isfinite(error), "Nonfinite audio after re-preparing the processor");
          peakError = std::max(peakError, error - std::abs(reference[i]) * rounding);
        }
        if (peakError > 1e-6) {
          std::cerr << previousRate << " to " << rate << " Hz, prior blocks=" << blocks
                    << ", restore=" << restore << ", peak error beyond rounding=" << peakError << '\n';
          throw std::runtime_error("Re-preparing the processor interrupted the restore fade");
        }
      }
    }
  }
  std::cout << "Restore fade preserved across all 44.1, 48 and 96 kHz rate pairs.\n";
}

void checkPreset(const std::filesystem::path& directory, const t3k::Processor& source,
                 const std::vector<float>& expected) {
  const auto path = directory / "rig.tonepreset";
  require(!std::filesystem::exists(path), "Use an empty directory for the preset check");
  source.savePreset(path);
  pulp::format::HeadlessHost restored(createTone3000);
  auto& processor = static_cast<t3k::Processor&>(*restored.processor());
  const auto values = processor.loadPreset(path);
  require(processor.gpuStatus().requested == source.gpuStatus().requested &&
          processor.serialize_plugin_state() == source.serialize_plugin_state(),
          "The preset changed the CPU/GPU preference or rig bytes");
  for (std::size_t i = 0; i < t3k::controls.size(); ++i) {
    const auto id = t3k::controls[i].id;
    require(values[i] == source.state().get_value(id), "Preset changed a saved control");
    restored.state().set_value(id, values[i]);
  }
  restored.prepare(48000, 128, 2, 2);
  require(render(restored) == expected, "Preset restore produced different samples");
  const auto before = processor.serialize_plugin_state();
  std::filesystem::resize_file(path, std::filesystem::file_size(path) - 1);
  bool rejected = false;
  try {
    processor.loadPreset(path);
  } catch (const std::runtime_error&) {
    rejected = true;
  }
  require(rejected && processor.serialize_plugin_state() == before, "Truncated preset changed the active rig");
  source.savePreset(path);
  const auto first = directory / "a-first.tonepreset";
  const auto last = directory / "z-last.tonepreset";
  std::filesystem::copy_file(path, first);
  std::filesystem::copy_file(path, last);
  t3k::PresetFolder presets(directory);
  require(presets.selected().empty() && presets.step(1) == first && presets.step(-1) == last,
          "A newly opened preset browser did not discover existing files");
  presets.select(path);
  require(presets.step(-1) == first && presets.step(1) == last,
          "Previous and next did not follow filename order");
  const auto externalDirectory = directory / "external";
  const auto external = externalDirectory / "external.tonepreset";
  std::filesystem::create_directory(externalDirectory);
  std::filesystem::copy_file(path, external);
  presets.select(external);
  require(presets.selected() == external && presets.directory() == directory &&
          presets.step(1) == first && presets.step(-1) == last,
          "Opening an external preset changed the user preset folder");
  std::filesystem::remove(external);
  std::filesystem::remove(externalDirectory);
  presets.select(first);
  require(presets.step(-1) == last, "Previous did not wrap from the first preset");
  presets.select(last);
  require(presets.step(1) == first, "Next did not wrap from the last preset");
  std::filesystem::remove(last);
  presets.refresh();
  require(presets.step(1) == first && presets.step(-1) == path,
          "Navigation after removing the active preset did not start at a list endpoint");
  std::filesystem::remove(first);
  std::cout << "Preset order, wraparound, and rescan passed.\n";
  std::cout << "Preset retained all controls and rendered identical samples. Truncation was rejected.\n";
  if (const char* oldPath = std::getenv("T3K_TEST_OLD_PRESET")) {
    const auto oldValues = processor.loadPreset(oldPath);
    require(oldValues[0] == 0.375f && oldValues[1] == 0.625f, "Legacy preset levels changed");
    for (std::size_t i = 2; i < t3k::controls.size(); ++i)
      require(oldValues[i] == t3k::controls[i].initial, "Legacy preset did not default a gate control");
    std::cout << "Legacy two-level preset reopened with default gate controls.\n";
  }
}

#if defined(T3K_CHECK_PLUGIN_FORMATS)
void checkClapState(const char* binary, const std::vector<uint8_t>& seed,
                    const std::vector<uint8_t>& assets, const std::vector<float>& expected,
                    uint32_t expectedTail) {
#if defined(_WIN32)
  const auto closeModule = [](HMODULE handle) { FreeLibrary(handle); };
  const std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(closeModule)> module(
      LoadLibraryW(std::filesystem::path(binary).c_str()), closeModule);
  if (!module) throw std::system_error(GetLastError(), std::system_category(), "Could not load CLAP");
  const auto* entry = reinterpret_cast<const clap_plugin_entry_t*>(GetProcAddress(module.get(), "clap_entry"));
#else
  const auto closeModule = [](void* handle) { dlclose(handle); };
  const std::unique_ptr<void, decltype(closeModule)> module(dlopen(binary, RTLD_LOCAL | RTLD_NOW), closeModule);
  if (!module) throw std::runtime_error(dlerror());
  const auto* entry = static_cast<const clap_plugin_entry_t*>(dlsym(module.get(), "clap_entry"));
#endif
  require(entry && entry->init(binary), "Could not initialize the CLAP entry");
  const std::unique_ptr<const clap_plugin_entry_t, void(*)(const clap_plugin_entry_t*)>
      initialized(entry, [](const clap_plugin_entry_t* instance) { instance->deinit(); });
  const auto* factory = static_cast<const clap_plugin_factory_t*>(entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
  require(factory && factory->get_plugin_count(factory) == 1, "Expected one CLAP descriptor");
  const auto* descriptor = factory->get_plugin_descriptor(factory, 0);
  require(descriptor != nullptr, "Could not read the CLAP descriptor");
  const auto noOp = [](const clap_host_t*) {};
  const clap_host_t host{CLAP_VERSION, nullptr, "TONE3000 State Check", "Generous Corp",
                         "", "1", [](const clap_host_t*, const char*) -> const void* { return nullptr; },
                         noOp, noOp, noOp};
  const std::unique_ptr<const clap_plugin_t, void(*)(const clap_plugin_t*)> plugin(
      factory->create_plugin(factory, &host, descriptor->id),
      [](const clap_plugin_t* instance) { instance->destroy(instance); });
  require(plugin && plugin->init(plugin.get()), "Could not initialize the CLAP plugin");
  const auto* state = static_cast<const clap_plugin_state_t*>(
      plugin->get_extension(plugin.get(), CLAP_EXT_STATE));
  require(state != nullptr, "CLAP state extension missing");

  auto load = [&](std::span<const uint8_t> bytes) {
    const clap_istream_t stream{&bytes, [](const clap_istream_t* input, void* dest, uint64_t requested) -> int64_t {
      auto& remaining = *static_cast<std::span<const uint8_t>*>(input->ctx);
      const auto count = std::min<uint64_t>(requested, remaining.size());
      if (count == 0) return 0;
      std::memcpy(dest, remaining.data(), count);
      remaining = remaining.subspan(count);
      return static_cast<int64_t>(count);
    }};
    return state->load(plugin.get(), &stream);
  };
  auto save = [&] {
    std::vector<uint8_t> bytes;
    const clap_ostream_t stream{&bytes, [](const clap_ostream_t* output, const void* source, uint64_t count) -> int64_t {
      auto& dest = *static_cast<std::vector<uint8_t>*>(output->ctx);
      const auto* first = static_cast<const uint8_t*>(source);
      dest.insert(dest.end(), first, first + count);
      return static_cast<int64_t>(count);
    }};
    require(state->save(plugin.get(), &stream), "CLAP state save failed");
    return bytes;
  };

  pulp::format::HeadlessHost reference(createTone3000);
  require(reference.load_state(seed), "Could not read the CLAP test seed");
  auto verify = [&](const std::vector<uint8_t>& bytes) {
    pulp::format::HeadlessHost restored(createTone3000);
    require(restored.load_state(bytes), "Could not restore the state saved by CLAP");
    require(restored.processor()->serialize_plugin_state() == assets, "CLAP changed the embedded assets");
    for (const auto& control : t3k::controls)
      require(restored.state().get_value(control.id) == reference.state().get_value(control.id),
              "CLAP changed a saved parameter");
    restored.prepare(48000, 128, 2, 2);
    require(render(restored, expectedTail) == expected, "State saved by CLAP rendered different samples");
  };
  require(load(seed), "CLAP rejected the embedded rig");
  const auto* tail = static_cast<const clap_plugin_tail_t*>(
      plugin->get_extension(plugin.get(), CLAP_EXT_TAIL));
  require(tail && tail->get(plugin.get()) == expectedTail, "CLAP reported the wrong IR tail length");
  auto saved = save();
  verify(saved);
  require(!load(std::span(saved).first(saved.size() - 1)), "CLAP accepted truncated host state");
  verify(save());
  require(plugin->activate(plugin.get(), 48000, 128, 128), "Could not activate CLAP");
  const bool started = plugin->start_processing(plugin.get());
  if (!started) plugin->deactivate(plugin.get());
  require(started, "Could not start CLAP processing");
  bool processed = true;
  const clap_input_events_t inputEvents{nullptr, [](const clap_input_events_t*) -> uint32_t { return 0; },
      [](const clap_input_events_t*, uint32_t) -> const clap_event_header_t* { return nullptr; }};
  const clap_output_events_t outputEvents{nullptr,
      [](const clap_output_events_t*, const clap_event_header_t*) { return false; }};
  const auto rendered = renderBlocks([&](auto& out, const auto& in) {
    float* input[]{const_cast<float*>(in.channel_ptr(0)), const_cast<float*>(in.channel_ptr(1))};
    float* output[]{out.channel_ptr(0), out.channel_ptr(1)};
    const clap_audio_buffer_t inputAudio{.data32 = input, .channel_count = 2};
    clap_audio_buffer_t outputAudio{.data32 = output, .channel_count = 2};
    const clap_process_t process{
        .steady_time = -1, .frames_count = 128, .audio_inputs = &inputAudio, .audio_outputs = &outputAudio,
        .audio_inputs_count = 1, .audio_outputs_count = 1, .in_events = &inputEvents, .out_events = &outputEvents};
    processed &= plugin->process(plugin.get(), &process) != CLAP_PROCESS_ERROR;
  }, expectedTail);
  plugin->stop_processing(plugin.get());
  plugin->deactivate(plugin.get());
  require(processed && rendered == expected, "Hosted CLAP rendered different samples");
  std::cout << "Hosted CLAP rendered identical samples, preserved state, and rejected truncation.\n";
}

#if defined(T3K_CHECK_AUV2)
void checkAuState(const char* binary, const std::vector<uint8_t>& seed,
                  const std::vector<float>& expected, unsigned tailFrames) {
  const auto closeModule = [](void* handle) { dlclose(handle); };
  const std::unique_ptr<void, decltype(closeModule)> module(dlopen(binary, RTLD_LOCAL | RTLD_NOW), closeModule);
  if (!module) throw std::runtime_error(dlerror());
  const auto factory = reinterpret_cast<AudioComponentFactoryFunction>(
      dlsym(module.get(), "Tone3000NativeAUFactory"));
  require(factory != nullptr, "Could not find the AU factory");
  const AudioComponentDescription description{kAudioUnitType_Effect, 'TnPv', 'Gnrs', 0, 0};
  const auto component = AudioComponentRegister(&description, CFSTR("TONE3000 local state check"), 1, factory);
  require(component != nullptr, "Could not register the local AU");

  const auto dispose = [](AudioUnit unit) { AudioComponentInstanceDispose(unit); };
  const auto makeUnit = [&] {
    AudioUnit unit = nullptr;
    require(AudioComponentInstanceNew(component, &unit) == noErr && unit != nullptr,
            "Could not instantiate the local AU");
    return std::unique_ptr<std::remove_pointer_t<AudioUnit>, decltype(dispose)>(unit, dispose);
  };
  const auto restore = [](AudioUnit unit, CFPropertyListRef state) {
    return AudioUnitSetProperty(unit, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0,
                                &state, sizeof(state)) == noErr;
  };
  auto original = makeUnit();
  CFPropertyListRef templateState = nullptr;
  UInt32 templateSize = sizeof(templateState);
  require(AudioUnitGetProperty(original.get(), kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global,
                               0, &templateState, &templateSize) == noErr && templateState &&
              CFGetTypeID(templateState) == CFDictionaryGetTypeID(), "AU could not supply ClassInfo");
  CFMutableDictionaryRef seedPlist = CFDictionaryCreateMutableCopy(
      nullptr, 0, static_cast<CFDictionaryRef>(templateState));
  CFRelease(templateState);
  require(seedPlist != nullptr, "Could not copy AU ClassInfo");
  CFDataRef data = CFDataCreate(nullptr, seed.data(), static_cast<CFIndex>(seed.size()));
  require(data != nullptr, "Could not create AU state payload");
  CFDictionaryRemoveValue(seedPlist, CFSTR("pulp-state-v2"));
  CFDictionarySetValue(seedPlist, CFSTR("pulp-state"), data);
  CFRelease(data);
  const bool restored = restore(original.get(), seedPlist);
  CFRelease(seedPlist);
  require(restored, "AU rejected active rig state");

  CFPropertyListRef saved = nullptr;
  UInt32 savedSize = sizeof(saved);
  require(AudioUnitGetProperty(original.get(), kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global,
                               0, &saved, &savedSize) == noErr && saved, "AU could not save ClassInfo");
  auto reopened = makeUnit();
  const bool reopenedOk = restore(reopened.get(), saved);
  CFRelease(saved);
  require(reopenedOk, "A fresh AU rejected saved ClassInfo");
  const auto unit = reopened.get();

  AudioStreamBasicDescription stream{};
  stream.mSampleRate = 48000;
  stream.mFormatID = kAudioFormatLinearPCM;
  stream.mFormatFlags = static_cast<UInt32>(kAudioFormatFlagsNativeFloatPacked) | kAudioFormatFlagIsNonInterleaved;
  stream.mBytesPerPacket = stream.mBytesPerFrame = sizeof(float);
  stream.mFramesPerPacket = 1;
  stream.mChannelsPerFrame = 2;
  stream.mBitsPerChannel = 32;
  for (const auto scope : {kAudioUnitScope_Input, kAudioUnitScope_Output}) {
    require(AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat, scope, 0,
                                 &stream, sizeof(stream)) == noErr, "AU rejected the test stream");
  }

  struct Input {
    const pulp::audio::BufferView<const float>* block = nullptr;
  } input;
  AURenderCallbackStruct callback{
      [](void* context, AudioUnitRenderActionFlags*, const AudioTimeStamp*, UInt32, UInt32 frames,
         AudioBufferList* buffers) -> OSStatus {
        const auto* block = static_cast<Input*>(context)->block;
        if (!block || buffers->mNumberBuffers != 2 || frames != block->num_samples())
          return kAudioUnitErr_InvalidPropertyValue;
        for (UInt32 channel = 0; channel < 2; ++channel) {
          auto& buffer = buffers->mBuffers[channel];
          const auto* source = block->channel_ptr(channel);
          if (buffer.mData) {
            if (buffer.mDataByteSize < frames * sizeof(float)) return kAudioUnitErr_InvalidPropertyValue;
            std::memcpy(buffer.mData, source, frames * sizeof(float));
          } else {
            buffer.mData = const_cast<float*>(source);
          }
          buffer.mDataByteSize = frames * sizeof(float);
          buffer.mNumberChannels = 1;
        }
        return noErr;
      }, &input};
  require(AudioUnitSetProperty(unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input,
                               0, &callback, sizeof(callback)) == noErr, "Could not connect the AU input");
  require(AudioUnitInitialize(unit) == noErr, "Could not initialize the reopened AU");

  AudioTimeStamp timestamp{};
  timestamp.mFlags = kAudioTimeStampSampleTimeValid;
  const auto renderAu = [&](auto& output, const auto& source) {
    input.block = &source;
    struct StereoBuffers {
      UInt32 count = 2;
      AudioBuffer buffers[2]{};
    } buffers;
    for (UInt32 channel = 0; channel < 2; ++channel)
      buffers.buffers[channel] = {1, 128 * sizeof(float), output.channel_ptr(channel)};
    require(AudioUnitRender(unit, nullptr, &timestamp, 0, 128,
                            reinterpret_cast<AudioBufferList*>(&buffers)) == noErr, "AU render failed");
    timestamp.mSampleTime += 128;
  };
  const auto rendered = renderBlocks(renderAu, tailFrames);
  require(rendered == expected, "Reopened AU rendered different samples");
  std::cout << "A fresh AU restored its saved ClassInfo and rendered identical samples.\n";

  const auto latency = [&] {
    Float64 seconds = 0;
    UInt32 size = sizeof(seconds);
    require(AudioUnitGetProperty(unit, kAudioUnitProperty_Latency, kAudioUnitScope_Global,
                                 0, &seconds, &size) == noErr, "Could not read AU latency");
    return std::lround(seconds * stream.mSampleRate);
  };
  const auto set = [&](AudioUnitParameterID param, float value) {
    require(AudioUnitSetParameter(unit, param, kAudioUnitScope_Global, 0, value, 0) == noErr,
            "AU rejected a pitch control");
    renderBlocks(renderAu);
  };
  set(t3k::pitchEnabledId, 0);
  const auto baseLatency = latency();
  set(t3k::pitchWindowId, 1.f / 3.f);
  set(t3k::pitchStepId, 0);
  constexpr float fractionalPitch = 27.5f / 48.f;
  set(t3k::pitchSemitonesId, fractionalPitch);
  set(t3k::pitchEnabledId, 1);
  require(latency() == baseLatency + 768, "AU did not report 30 ms pitch window latency");
  AudioUnitParameterValue restoredPitch = 0;
  require(AudioUnitGetParameter(unit, t3k::pitchSemitonesId, kAudioUnitScope_Global, 0,
                                &restoredPitch) == noErr && restoredPitch == fractionalPitch &&
              t3k::PitchStage::decodeSemitones(restoredPitch) == 3.5f,
          "AU quantized a fractional pitch with Step disabled");
  set(t3k::pitchWindowId, 1);
  require(latency() == baseLatency + 1488, "AU did not update 60 ms pitch window latency");
  require(AudioUnitSetParameter(unit, t3k::pitchEnabledId, kAudioUnitScope_Global,
                                0, 0, 0) == noErr, "AU rejected pitch bypass");
  unsigned bypassBlocks = 0;
  renderBlocks([&](auto& output, const auto& source) {
    renderAu(output, source);
    if (++bypassBlocks == 1)
      require(latency() == baseLatency + 1488, "AU announced bypass latency during the pitch fade");
  });
  require(latency() == baseLatency, "AU did not restore bypass latency");
  require(AudioUnitUninitialize(unit) == noErr, "Could not uninitialize the AU");
  std::cout << "AU pitch latency followed power and buffer changes (0, 768, 1488, 0 added samples).\n";
}
#endif

void checkVst3State(const char* bundle, const std::vector<uint8_t>& seed,
                    const std::vector<float>& expected, unsigned tailFrames) {
  pulp::host::PluginInfo info;
  info.name = "TONE3000 Native Preview";
  info.path = bundle;
  info.format = pulp::host::PluginFormat::VST3;
  auto first = pulp::host::PluginSlot::load(info);
  require(first != nullptr, "Could not load VST3 bundle");
  require(first->restore_state(seed), "VST3 rejected the embedded rig");
  auto saved = first->save_state();
  require(!saved.empty(), "VST3 did not save state");
  first.reset();

  auto reopened = pulp::host::PluginSlot::load(info);
  require(reopened != nullptr, "Could not reopen VST3 bundle");
  require(reopened->restore_state(saved), "VST3 could not reopen its saved state");
  auto truncated = saved;
  truncated.pop_back();
  require(!reopened->restore_state(truncated), "VST3 accepted truncated state");
  require(reopened->save_state() == saved, "Rejected restore changed the VST3 state");
  require(reopened->prepare(48000, 128), "Could not prepare reopened VST3");
  pulp::midi::MidiBuffer midiIn, midiOut;
  const pulp::host::ParameterEventQueue parameters;
  const auto rendered = renderBlocks([&](auto& out, const auto& in) {
    reopened->process(out, in, midiIn, midiOut, parameters, 128);
  }, tailFrames);
  reopened->release();
  require(rendered == expected, "Reopened VST3 rendered different samples");
  std::cout << "A fresh VST3 instance restored its saved rig and rendered identical samples.\n";
}
#endif

}  // namespace

void checkPreviewGpuDelay(const char* a1Model, std::string_view wetMutant = {}) {
  require(wetMutant.empty() || wetMutant == "silent-block" ||
              wetMutant == "wrong-delay" || wetMutant == "lost-history",
          "Unknown wet-output mutant");
  using t3k::GpuDelayChoice;
  static_assert(t3k::gpuDelaySamples(false, GpuDelayChoice::safer) == 384);
  static_assert(t3k::gpuDelaySamples(true, GpuDelayChoice::safer) == 768);
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
  static_assert(t3k::gpuDelaySamples(false, GpuDelayChoice::lower) == 256);
  static_assert(t3k::gpuDelaySamples(true, GpuDelayChoice::lower) == 512);
#else
  static_assert(t3k::gpuDelaySamples(false, GpuDelayChoice::lower) == 384);
  static_assert(t3k::gpuDelaySamples(true, GpuDelayChoice::lower) == 768);
#endif
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
  static_assert(t3k::a2::mayReadPreviewRecord(false, false));
  static_assert(!t3k::a2::mayReadPreviewRecord(false, true));
  static_assert(t3k::a2::mayReadPreviewRecord(true, true));
  require(t3k::a2::previewDigest("Mac17,7-26C62-lite.json") ==
              "5bf2258759b03e8ca4b79beb0c4fc4e4bfa5f51d0b0c59634a855c57f89c9149" &&
          t3k::a2::previewDigest("Mac17,7-26C62-full.json").empty() &&
          t3k::explainA2Gpu("preview_full_not_measured").detail ==
              "A2 Full GPU is not measured on this Mac and macOS build. Using CPU.",
          "M5 Full was bundled or its CPU fallback reason is unclear");
#endif
  std::ifstream modelFile(a1Model, std::ios::binary);
  const std::vector<uint8_t> modelBytes{std::istreambuf_iterator<char>(modelFile), {}};
  require(!modelBytes.empty(), "A1 delay measurement needs model bytes");
  // The ordinary tiny A1 fixture has a one-sample kernel. A history-reset
  // mutant needs a model with actual recurrent state to test that assertion.
  const auto recurrentBytes = wetMutant == "lost-history"
      ? t3k::fixtures::a1Bytes([](const auto& candidate) {
          try { t3k::NamStage probe; probe.load(candidate); return true; }
          catch (const std::exception&) { return false; }
        }) : std::vector<uint8_t>{};
  const auto& selectedBytes = wetMutant == "lost-history" ? recurrentBytes : modelBytes;
  for (const auto choice : {GpuDelayChoice::safer, GpuDelayChoice::lower}) {
    t3k::NamStage stage;
    stage.load(selectedBytes);
    stage.prepare(48000, 128, 0.0f, selectedBytes, 48000, {}, false, false, -1, nullptr,
                  t3k::gpuLeadBlocks(false, choice), true);
    const auto expected = t3k::gpuDelaySamples(false, choice);
    require(stage.latencySamples() == static_cast<int>(expected),
            "A1 prepared delay differs from its reported latency");
    unsigned first = 0;
    for (unsigned sample = 0; sample < expected + 64; ++sample) {
      const float actual = stage.delayDry(sample == 17 ? .25f : 0.0f);
      if (actual != 0.0f && !first) first = sample;
    }
    require(first == 17 + expected, "A1 measured impulse delay differs from its latency");
    t3k::NamStage wet, reference;
    wet.load(selectedBytes);
    reference.load(selectedBytes);
    wet.prepare(48000, 128, 0.0f, selectedBytes, 48000, {}, false, false, -1, nullptr,
                t3k::gpuLeadBlocks(false, choice), true);
    reference.prepare(48000, 128);
    require(wet.latencySamples() == static_cast<int>(expected),
            "A1 wet stage changed its prepared delay");
    t3k::GpuRigProtection wetProtection, referenceProtection;
    std::array<float, 384> lag{};
    std::size_t lagAt = 0;
    double alignedError = 0, dryError = 0, wetEnergy = 0;
    bool checkedFirstWindow = false;
    unsigned firstValidWindow = 160;
    for (unsigned block = 0; block < 160; ++block) {
      for (unsigned i = 0; i < 128; ++i)
        wet.input()[i] = reference.input()[i] =
            .08f * std::sin((block * 128 + i) * .0193f);
      const auto started = std::chrono::steady_clock::now();
      const bool validWindow = wet.startupPadding() == 0;
      if (validWindow && firstValidWindow == 160) firstValidWindow = block;
      if (wetMutant == "lost-history" && block == 100 && choice == GpuDelayChoice::safer)
        t3k::NamStageTestAccess::resetModelHistory(reference);
      const auto* dry = reference.process(128, referenceProtection, 128);
      const auto* actual = wet.process(128, wetProtection, 128);
      double windowEnergy = 0, windowPeakError = 0;
      for (unsigned i = 0; i < 128; ++i) {
        const float delayed = lag[lagAt];
        lag[lagAt] = dry[i];
        lagAt = (lagAt + 1) % expected;
        if (!validWindow) continue;
        float observed = actual[i];
        if (choice == GpuDelayChoice::safer && !checkedFirstWindow) {
          if (wetMutant == "silent-block") observed = 0;
        }
        if (block == 100 && choice == GpuDelayChoice::safer) {
          if (wetMutant == "wrong-delay") observed = dry[i];
        }
        const double aligned = static_cast<double>(observed) - delayed;
        const double unaligned = static_cast<double>(observed) - dry[i];
        alignedError += aligned * aligned;
        dryError += unaligned * unaligned;
        wetEnergy += static_cast<double>(observed) * observed;
        windowEnergy += static_cast<double>(observed) * observed;
        windowPeakError = std::max(windowPeakError, std::abs(aligned));
      }
      if (validWindow) {
        require(windowEnergy > 1e-8 && windowPeakError < 1e-4,
                "A1 post-priming wet window was silent or lost its delay history");
        checkedFirstWindow = true;
      }
      std::this_thread::sleep_until(started + std::chrono::milliseconds(3));
    }
    const auto delivered = wet.gpuDelivery();
    require(firstValidWindow == expected / 128,
            "A1 wet check skipped the first delayed reference window");
    std::cout << "A1 lead " << t3k::gpuLeadBlocks(false, choice) << ": GPU blocks "
              << delivered.gpu_blocks << ", fallback " << delivered.cpu_fallback_blocks
              << ", aligned error " << alignedError << ", dry error " << dryError << '\n';
    require(delivered.gpu_blocks > 0 && wetEnergy > 1e-5 && alignedError < dryError * .9,
            "A1 GPU wet output did not align with its delayed CPU reference");
  }
  const auto a2Bytes = t3k::fixtures::a2SignalBytes();
  for (const float size : {0.0f, 1.0f}) {
    const auto selected = t3k::importA2Model(a2Bytes, size);
    require(selected && selected->kind == (size == 0.0f ? t3k::A2Model::Kind::Lite
                                                       : t3k::A2Model::Kind::Full) &&
                selected->index == (size == 0.0f ? 0u : 1u),
            "A2 delay control did not select the requested Lite or Full tier");
    for (const auto choice : {GpuDelayChoice::safer, GpuDelayChoice::lower}) {
      auto reserve = t3k::NamStageTestAccess::delayedA2(a2Bytes,
          t3k::gpuLeadBlocks(true, choice), selected->index);
      require(reserve != nullptr, "A2 delay control could not prepare its CPU reserve");
      const auto expected = t3k::gpuDelaySamples(true, choice);
      require(reserve->latencySamples() == static_cast<int>(expected),
              "A2 prepared delay differs from its reported latency");
      unsigned first = 0;
      for (unsigned sample = 0; sample < expected + 64; ++sample) {
        const float actual = reserve->delayDry(sample == 17 ? .25f : 0.0f);
        if (actual != 0.0f && !first) first = sample;
      }
      require(first == 17 + expected, "A2 measured impulse delay differs from its latency");
    }
  }
#if !defined(T3K_HAS_A2_PREVIEW_RECORDS) || !T3K_HAS_A2_PREVIEW_RECORDS
  pulp::format::HeadlessHost strict(createTone3000);
  auto& strictRig = static_cast<t3k::Processor&>(*strict.processor());
  strictRig.loadModel(a1Model);
  strict.prepare(48000, 128, 2, 2);
  const auto strictState = strictRig.serialize_plugin_state();
  require(!strictRig.setGpuDelayChoice(false, GpuDelayChoice::lower) &&
              !strictRig.setGpuDelayChoice(true, GpuDelayChoice::lower),
          "Strict build accepted a preview delay selection");
  strictRig.resetGpuDelayToSafe();
  const auto strictDelay = strictRig.gpuDelayState();
  require(strictRig.serialize_plugin_state() == strictState &&
              strictDelay.a1 == GpuDelayChoice::safer &&
              strictDelay.a2 == GpuDelayChoice::safer && !strictDelay.pending,
          "Strict build emitted preview delay state");
  // The preview extension is not a strict decoder. Reject complete and
  // truncated T3D1 states through both host and preset entry points.
  const auto path = std::filesystem::temp_directory_path() /
      ("tone3000-strict-preview-tag-" + std::to_string(
          std::chrono::steady_clock::now().time_since_epoch().count()) + ".tonepreset");
  strictRig.savePreset(path);
  std::ifstream originalFile(path, std::ios::binary);
  const std::vector<uint8_t> originalPreset{std::istreambuf_iterator<char>(originalFile), {}};
  require(originalPreset.size() >= strictState.size() &&
              std::equal(strictState.rbegin(), strictState.rend(), originalPreset.rbegin()),
          "Strict preset did not embed its plugin state");
  const auto rejectPreview = [&](const std::vector<uint8_t>& tagged) {
    require(!strictRig.deserialize_plugin_state(tagged) &&
                strictRig.serialize_plugin_state() == strictState,
            "Strict host-state decoder accepted or mutated a preview tag");
    {
      std::ofstream output(path, std::ios::binary | std::ios::trunc);
      output.write(reinterpret_cast<const char*>(originalPreset.data()),
                   static_cast<std::streamsize>(originalPreset.size() - strictState.size()));
      output.write(reinterpret_cast<const char*>(tagged.data()),
                   static_cast<std::streamsize>(tagged.size()));
    }
    bool refused = false;
    try { strictRig.loadPreset(path); }
    catch (const std::runtime_error&) { refused = true; }
    require(refused && strictRig.serialize_plugin_state() == strictState,
            "Strict preset decoder accepted or mutated a preview tag");
  };
  const std::array<uint8_t, 10> extension{'T','3','G','1','T','3','D','1',1,1};
  require(strictState.size() > 4 && std::memcmp(strictState.data(), "T3G0", 4) == 0,
          "Strict control did not serialize the expected CPU state tag");
  for (std::size_t prefix = 1; prefix < extension.size(); ++prefix) {
    std::vector<uint8_t> truncated(extension.begin(), extension.begin() + prefix);
    rejectPreview(truncated);
  }
  std::vector<uint8_t> tagged(extension.begin(), extension.end());
  tagged.insert(tagged.end(), strictState.begin() + 4, strictState.end());
  rejectPreview(tagged); // Valid Lower preferences are still preview-only.
  tagged[8] = 2;
  rejectPreview(tagged);
  std::filesystem::remove(path);
  strict.release();
  std::cout << "strict GPU delay: fixed leads, original state bytes and T3D1 host/preset refusals passed\n";
  return;
#endif
  pulp::format::HeadlessHost host(createTone3000);
  auto& rig = static_cast<t3k::Processor&>(*host.processor());
  rig.loadModel(a1Model);
  host.prepare(48000, 128, 2, 2);
  require(!rig.gpuStatus().requested && !rig.gpuStatus().gpuStages,
          "New A1 session did not default to CPU");
  pulp::format::HeadlessHost cpuControl(createTone3000);
  static_cast<t3k::Processor&>(*cpuControl.processor()).loadModel(a1Model);
  cpuControl.prepare(48000, 128, 2, 2);
  const auto wetBlock = [](pulp::format::HeadlessHost& playback, unsigned block) {
    pulp::audio::Buffer<float> input(2, 128), output(2, 128);
    for (unsigned i = 0; i < 128; ++i)
      input.channel(0)[i] = input.channel(1)[i] = .05f * std::sin((block * 128 + i) * .017f);
    pulp::format::ProcessContext context;
    context.sample_rate = 48000;
    context.num_samples = 128;
    context.process_mode = pulp::format::ProcessMode::Realtime;
    context.render_speed_hint = pulp::format::RenderSpeedHint::Realtime;
    auto out = output.view();
    const auto in = std::as_const(input).view();
    playback.process(out, in, context);
    std::array<float, 128> samples{};
    std::ranges::copy(output.channel(0), samples.begin());
    return samples;
  };
  for (unsigned block = 0; block < 16; ++block)
    require(wetBlock(host, block) == wetBlock(cpuControl, block),
            "CPU reference differed before the GPU request");
  const auto playingCpuRaw = rig.serialize_plugin_state();
  const auto playingCpuState = host.save_state();
  pulp::format::HeadlessHost gpuStateHost(createTone3000);
  require(gpuStateHost.load_state(playingCpuState), "Could not seed GPU restore state");
  gpuStateHost.prepare(48000, 128, 2, 2);
  auto& gpuStateRig = static_cast<t3k::Processor&>(*gpuStateHost.processor());
  gpuStateRig.setGpuRequested(true);
  gpuStateHost.release();
  gpuStateHost.prepare(48000, 128, 2, 2);
  const auto playingGpuState = gpuStateHost.save_state();
  const auto cpuIdentity = rig.catalogReplaceTarget(0).value().identity.lock();
  const auto cpuGeneration = rig.restoreGeneration();
  require(host.load_state(playingGpuState) && cpuIdentity ==
              rig.catalogReplaceTarget(0).value().identity.lock() &&
              rig.gpuStatus().pendingGpuSwitch && !rig.gpuStatus().gpuStages &&
              !rig.latency_samples() && rig.restoreGeneration() != cpuGeneration &&
              !rig.undoChain(),
          "Prepared CPU restore started a fresh GPU stage before host prepare");
  const auto repeatedPending = host.save_state();
  require(host.load_state(repeatedPending) && cpuIdentity ==
              rig.catalogReplaceTarget(0).value().identity.lock() &&
              rig.gpuStatus().pendingGpuSwitch && !rig.latency_samples(),
          "Reloading a pending GPU preference replaced its playing CPU stage");
  rig.setGpuRequested(true);
  require(rig.gpuStatus().pendingGpuSwitch && rig.gpuStatus().available &&
              !rig.gpuStatus().gpuStages && !rig.latency_samples() &&
              describeGpuStatus(rig.gpuStatus()).find("pending") != std::string::npos &&
              describeGpuStatus(rig.gpuStatus(), t3k::GpuStatusDetail::Summary) ==
                  "CPU audio · pending",
          "Explicit A1 GPU toggle changed a playing CPU path");
  for (unsigned block = 16; block < 48; ++block) {
    const auto actual = wetBlock(host, block);
    require(actual == wetBlock(cpuControl, block) &&
                std::ranges::any_of(actual, [](float sample) { return std::abs(sample) > 1e-6f; }) &&
                !rig.latency_samples(),
            "Pending GPU-on request interrupted continuous wet CPU audio");
  }
  host.release();
  host.prepare(48000, 128, 2, 2);
  require(!rig.gpuStatus().pendingGpuSwitch && rig.gpuStatus().gpuStages == 1 &&
              rig.latency_samples() == 384,
          "Host prepare did not apply the safer GPU path and latency together");
  for (unsigned block = 48; block < 96; ++block) (void)wetBlock(host, block);
  const auto gpuIdentity = rig.catalogReplaceTarget(0).value().identity.lock();
  const auto gpuGeneration = rig.restoreGeneration();
  require(host.load_state(playingCpuState) && gpuIdentity ==
              rig.catalogReplaceTarget(0).value().identity.lock() &&
              rig.gpuStatus().pendingGpuSwitch && rig.gpuStatus().gpuStages == 1 &&
              rig.latency_samples() == 384 && rig.restoreGeneration() != gpuGeneration &&
              !rig.setBlockSettings(0, *rig.blockSettings(0), gpuGeneration),
          "Prepared GPU restore discarded the playing stage before host prepare");
  rig.setGpuRequested(false);
  require(rig.gpuStatus().pendingGpuSwitch && rig.latency_samples() == 384,
          "Pending GPU-off request changed host latency before prepare");
  const auto pendingOff = rig.gpuStatus();
  const auto pendingOffText = describeGpuStatus(pendingOff);
  require(pendingOffText.find("pending") != std::string::npos &&
              (pendingOff.dropoutBlocks
                   ? pendingOffText.find("CPU until audio restarts") != std::string::npos
                   : pendingOffText.starts_with("GPU")),
          "Pending GPU-off status hid the playing path");
  const auto pendingOffSummary = describeGpuStatus(pendingOff, t3k::GpuStatusDetail::Summary);
  require(pendingOffSummary.size() < 60 && pendingOffSummary.find("pending") != std::string::npos &&
              (pendingOff.dropoutBlocks ? pendingOffSummary.starts_with("Dropout · CPU")
                                        : pendingOffSummary.starts_with("GPU audio")),
          "Pending GPU summary clipped the playing engine");
  t3k::Processor::GpuStatus mixedPending{.requested = false, .pendingGpuSwitch = true,
                                         .latencySamples = 384};
  mixedPending.addGpuStage({.selected_engine = pulp::gpu_audio::GpuAudioEngine::Gpu},
                           {.gpu_blocks = 2});
  mixedPending.addGpuStage({.selected_engine = pulp::gpu_audio::GpuAudioEngine::Cpu},
                           {.cpu_fallback_blocks = 1});
  require(describeGpuStatus(mixedPending, t3k::GpuStatusDetail::Summary)
              .starts_with("GPU + CPU fallback · +384 · pending"),
          "Pending mixed-delivery summary hid the CPU fallback");
  mixedPending.dropoutBlocks = 1;
  require(describeGpuStatus(mixedPending, t3k::GpuStatusDetail::Summary)
              .starts_with("Dropout · CPU · +384 · pending"),
          "Pending dropout summary hid the protected CPU path");
  require(playingCpuRaw.size() > 4 && std::memcmp(playingCpuRaw.data(), "T3G0", 4) == 0,
          "Could not form the legacy CPU restore control");
  const std::vector<uint8_t> legacyCpu(playingCpuRaw.begin() + 4, playingCpuRaw.end());
  require(rig.deserialize_plugin_state(legacyCpu) && rig.serialize_plugin_state() == legacyCpu &&
              rig.gpuStatus().pendingGpuSwitch && rig.latency_samples() == 384,
          "Prepared tagless CPU restore lost its pending state or playing delay");
  rig.setGpuRequested(false);
  const auto explicitCpu = rig.serialize_plugin_state();
  require(explicitCpu.size() > 4 && std::memcmp(explicitCpu.data(), "T3G0", 4) == 0,
          "Direct CPU choice after pending tagless restore stayed implicit");
  require(rig.deserialize_plugin_state(legacyCpu) && rig.serialize_plugin_state() == legacyCpu,
          "Could not restore tagless CPU state before selecting a delay");
  require(rig.setGpuDelayChoice(false, GpuDelayChoice::lower),
          "Could not set a delay after pending tagless restore");
  const auto explicitDelay = rig.serialize_plugin_state();
  require(explicitDelay.size() > 10 && std::memcmp(explicitDelay.data(), "T3G0T3D1", 8) == 0,
          "Delay choice after pending tagless restore did not serialize explicitly");
  for (unsigned block = 96; block < 112; ++block) {
    const auto actual = wetBlock(host, block);
    require(std::ranges::any_of(actual, [](float sample) { return std::abs(sample) > 1e-6f; }) &&
                rig.latency_samples() == 384,
            "Pending GPU-off request interrupted continuous wet audio");
  }
  rig.setGpuRequested(true);
  require(rig.setGpuDelayChoice(false, GpuDelayChoice::lower) &&
          rig.setGpuDelayChoice(true, GpuDelayChoice::lower) &&
          !rig.setGpuDelayChoice(false, static_cast<GpuDelayChoice>(2)) &&
          rig.gpuDelayState().pending && rig.latency_samples() == 384,
          "A pending delay changed the playing path or accepted an invalid choice");
  const auto saved = host.save_state();
  require(!saved.empty(), "GPU delay choice was not serialized");
  const auto retainedBeforeReset = t3k::NamStageTestAccess::retiredRigs(rig);
  std::atomic<bool> inspectReset{false}, resetDone{false};
  std::atomic<unsigned> resetObservations{0};
  std::atomic<unsigned> resetReaders{0};
  bool resetComplete = true, readerReached = false;
  std::exception_ptr resetError;
  std::thread resetReader([&] {
    try {
      while (!resetDone.load(std::memory_order_acquire)) {
        if (!inspectReset.load(std::memory_order_acquire)) {
          std::this_thread::yield();
          continue;
        }
        resetReaders.fetch_add(1, std::memory_order_acq_rel);
        if (!inspectReset.load(std::memory_order_acquire)) {
          resetReaders.fetch_sub(1, std::memory_order_acq_rel);
          continue;
        }
        const auto state = rig.serialize_plugin_state();
        const bool tagged = state.size() >= 10 && std::memcmp(state.data() + 4, "T3D1", 4) == 0;
        const bool complete = !tagged || (state[8] == 1 && state[9] == 1);
        resetReaders.fetch_sub(1, std::memory_order_acq_rel);
        require(complete, "A concurrent state save observed a partly reset delay choice");
        resetObservations.fetch_add(1, std::memory_order_relaxed);
      }
    } catch (...) { resetError = std::current_exception(); }
  });
  for (unsigned round = 0; round < 200; ++round) {
    while (resetReaders.load(std::memory_order_acquire)) std::this_thread::yield();
    rig.setGpuDelayChoice(false, GpuDelayChoice::lower);
    rig.setGpuDelayChoice(true, GpuDelayChoice::lower);
    inspectReset.store(true, std::memory_order_release);
    if (round == 0) {
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
      while (!(readerReached = resetObservations.load(std::memory_order_acquire) > 0) &&
             std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    }
    rig.resetGpuDelayToSafe();
    inspectReset.store(false, std::memory_order_release);
    const auto state = rig.gpuDelayState();
    resetComplete &= state.a1 == GpuDelayChoice::safer && state.a2 == GpuDelayChoice::safer;
  }
  resetDone.store(true, std::memory_order_release);
  resetReader.join();
  if (resetError) std::rethrow_exception(resetError);
  require(resetComplete && readerReached &&
              t3k::NamStageTestAccess::retiredRigs(rig) == retainedBeforeReset,
          "Atomic resets were not observed or grew retired rigs");
  rig.setGpuDelayChoice(false, GpuDelayChoice::lower);
  rig.setGpuDelayChoice(true, GpuDelayChoice::lower);
#if defined(__APPLE__)
  const auto footprint = [] {
    task_vm_info_data_t info{};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    require(task_info(mach_task_self(), TASK_VM_INFO,
                      reinterpret_cast<task_info_t>(&info), &count) == KERN_SUCCESS,
            "Could not read process footprint for delay stress");
    return static_cast<std::uint64_t>(info.phys_footprint);
  };
  const auto footprintBeforeEdits = footprint();
#endif
  const auto rawState = rig.serialize_plugin_state();
  require(rawState.size() > 10 && std::memcmp(rawState.data(), "T3G1T3D1", 8) == 0,
          "GPU delay state lacks its explicit versioned tag");
  auto invalidDelay = rawState;
  invalidDelay[8] = 2;
  pulp::format::HeadlessHost invalidRestore(createTone3000);
  require(!static_cast<t3k::Processor&>(*invalidRestore.processor()).deserialize_plugin_state(invalidDelay),
          "Session restore accepted an invalid GPU delay");
  auto truncatedDelay = rawState;
  truncatedDelay.resize(10); // Preference and valid choices, but no rig.
  require(!rig.deserialize_plugin_state(truncatedDelay) && rig.serialize_plugin_state() == rawState,
          "Truncated GPU delay state cleared a playing rig");
  // Repeated UI requests only publish immutable control state. Every callback
  // must continue on the old prepared transport without changing its PDC.
  previewAudioAllocations.store(0, std::memory_order_relaxed);
  pulp::audio::Buffer<float> input(2, 128), output(2, 128);
  pulp::format::ProcessContext serialContext;
  serialContext.sample_rate = 48000;
  serialContext.num_samples = 128;
  serialContext.process_mode = pulp::format::ProcessMode::Realtime;
  serialContext.render_speed_hint = pulp::format::RenderSpeedHint::Realtime;
  for (unsigned block = 0; block < 220; ++block) {
    if (block % 40 == 0) rig.setGpuRequested(false);
    if (block % 40 == 1) rig.setGpuRequested(true);
    if (block % 55 == 4) rig.loadModel(a1Model);
    const auto retiredBeforeDelay = t3k::NamStageTestAccess::retiredRigs(rig);
    require(rig.setGpuDelayChoice(false, block % 2 ? GpuDelayChoice::lower : GpuDelayChoice::safer),
            "A1 delay request failed");
    require(rig.setGpuDelayChoice(true, block % 3 ? GpuDelayChoice::lower : GpuDelayChoice::safer),
            "A2 delay request failed");
    require(t3k::NamStageTestAccess::retiredRigs(rig) <= retiredBeforeDelay,
            "Delay-only edits accumulated retired rigs");
    if (block % 55 == 10) {
      const double rate = block % 2 ? 44100.0 : 48000.0;
      host.release();
      host.prepare(rate, 128, 2, 2);
      serialContext.sample_rate = rate;
      const auto status = rig.gpuStatus();
      const auto choice = rig.gpuDelayState();
      require(!choice.pending && status.latencySamples ==
                  (status.gpuStages ? static_cast<int>(std::lround(
                      t3k::gpuDelaySamples(false, choice.a1) * rate / 48000.0)) : 0),
              "Stop/prepare did not apply the selected delay and PDC together");
    }
    for (unsigned i = 0; i < 128; ++i)
      input.channel(0)[i] = input.channel(1)[i] = .05f * std::sin((block * 128 + i) * .02f);
    auto outView = output.view();
    const auto inView = std::as_const(input).view();
    {
      PreviewAudioCallbackScope callback;
      host.process(outView, inView, serialContext);
    }
    for (float value : output.channel(0)) require(std::isfinite(value), "Delay edit rendered NaN");
  }
  host.release();
  host.prepare(48000, 128, 2, 2);
  std::atomic<unsigned> callbacks{0};
  std::atomic<bool> editsDone{false};
  std::exception_ptr audioError;
  std::thread audio([&] {
    try {
      pulp::audio::Buffer<float> liveInput(2, 128), liveOutput(2, 128);
      for (auto channel : {0, 1})
        std::ranges::fill(liveInput.channel(channel), .04f);
      const auto in = std::as_const(liveInput).view();
      auto out = liveOutput.view();
      pulp::format::ProcessContext context;
      context.sample_rate = 48000;
      context.num_samples = 128;
      context.process_mode = pulp::format::ProcessMode::Realtime;
      context.render_speed_hint = pulp::format::RenderSpeedHint::Realtime;
      while (!editsDone.load(std::memory_order_acquire) || callbacks.load() < 512) {
        {
          PreviewAudioCallbackScope callback;
          host.process(out, in, context);
        }
        for (const auto value : liveOutput.channel(0))
          if (!std::isfinite(value)) throw std::runtime_error("Concurrent delay edit rendered NaN");
        callbacks.fetch_add(1, std::memory_order_release);
        std::this_thread::yield();
      }
    } catch (...) { audioError = std::current_exception(); }
  });
  std::exception_ptr editError;
  try {
    for (unsigned edit = 0; edit < 220; ++edit) {
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
      while (callbacks.load(std::memory_order_acquire) <= edit) {
        require(std::chrono::steady_clock::now() < deadline,
                "Audio callback did not advance during concurrent delay edits");
        std::this_thread::yield();
      }
      const auto retiredBeforeDelay = t3k::NamStageTestAccess::retiredRigs(rig);
      require(rig.setGpuDelayChoice(false, edit % 2 ? GpuDelayChoice::lower : GpuDelayChoice::safer) &&
                  rig.setGpuDelayChoice(true, edit % 3 ? GpuDelayChoice::lower : GpuDelayChoice::safer),
              "Concurrent GPU delay request failed");
      require(t3k::NamStageTestAccess::retiredRigs(rig) <= retiredBeforeDelay,
              "Concurrent delay-only edits accumulated retired rigs");
      if (edit % 40 == 0) rig.setGpuRequested(false);
      if (edit % 40 == 1) rig.setGpuRequested(true);
      if (edit % 55 == 4) rig.loadModel(a1Model);
    }
  } catch (...) { editError = std::current_exception(); }
  editsDone.store(true, std::memory_order_release);
  audio.join();
  if (audioError) std::rethrow_exception(audioError);
  if (editError) std::rethrow_exception(editError);
  require(callbacks.load() >= 512, "Concurrent delay edit did not exercise 512 callbacks");
  require(previewAudioAllocations.load(std::memory_order_relaxed) == 0,
          "GPU delay edit allocated on the audio callback thread");
#if defined(__APPLE__)
  const auto footprintAfterEdits = footprint();
  require(footprintAfterEdits <= footprintBeforeEdits + 64ULL * 1024 * 1024,
          "GPU delay stress exceeded its bounded process-footprint allowance");
  std::cout << "440-edit process footprint before " << footprintBeforeEdits
            << " bytes, after " << footprintAfterEdits << " bytes, delta "
            << (static_cast<std::int64_t>(footprintAfterEdits) -
                static_cast<std::int64_t>(footprintBeforeEdits)) << " bytes\n";
#endif
  pulp::format::HeadlessHost restored(createTone3000);
  require(restored.load_state(saved), "GPU delay session restore failed");
  auto& reopened = static_cast<t3k::Processor&>(*restored.processor());
  const auto choices = reopened.gpuDelayState();
  require(choices.a1 == GpuDelayChoice::lower && choices.a2 == GpuDelayChoice::lower,
          "GPU delay choices were not saved with the session");
  rig.setGpuRequested(false);
  restored.prepare(48000, 128, 2, 2);
  require(reopened.gpuStatus().gpuStages == 1 && reopened.latency_samples() == 256 &&
          !reopened.gpuDelayState().pending, "A1 lower path or reported latency is wrong after prepare");
  host.release();
  rig.setGpuRequested(true);
  host.prepare(48000, 128, 2, 2);
  require(rig.gpuStatus().gpuStages == 1, "Could not establish the playing GPU path for the off switch");
  rig.setGpuRequested(false);
  const auto playingLatency = rig.latency_samples();
  require(rig.gpuStatus().pendingGpuSwitch && playingLatency > 0 &&
              rig.gpuStatus().gpuStages == 1,
          "GPU toggle off changed the playing path or latency before host prepare");
  host.release();
  host.prepare(48000, 128, 2, 2);
  require(!rig.latency_samples() && !rig.gpuStatus().gpuStages && !rig.gpuStatus().pendingGpuSwitch,
          "Host prepare did not restore CPU audio and latency together");
  reopened.setGpuRequested(false);
  host.release();
  restored.release();
  std::vector<std::unique_ptr<pulp::format::HeadlessHost>> instances;
  for (unsigned index = 0; index < 4; ++index) {
    auto instance = std::make_unique<pulp::format::HeadlessHost>(createTone3000);
    auto& processor = static_cast<t3k::Processor&>(*instance->processor());
    processor.loadModel(a1Model);
    instance->prepare(48000, 128, 2, 2);
    processor.setGpuRequested(true);
    instance->release();
    instance->prepare(48000, 128, 2, 2);
    require(processor.gpuStatus().gpuStages == 1, "A delay edit leaked a GPU slot");
    instances.push_back(std::move(instance));
  }
  instances.clear();  // Plug-in removal while its worker and model are alive.
  pulp::format::HeadlessHost afterRemoval(createTone3000);
  auto& after = static_cast<t3k::Processor&>(*afterRemoval.processor());
  after.loadModel(a1Model);
  afterRemoval.prepare(48000, 128, 2, 2);
  after.setGpuRequested(true);
  afterRemoval.release();
  afterRemoval.prepare(48000, 128, 2, 2);
  require(after.gpuStatus().gpuStages == 1, "Removed plug-ins left a GPU slot occupied");
  using namespace pulp::gpu_audio;
  for (const auto failure : {GpuAudioForce::Unavailable, GpuAudioForce::Software}) {
    pulp::format::HeadlessHost refused(createTone3000), reference(createTone3000);
    auto& selected = static_cast<t3k::Processor&>(*refused.processor());
    selected.loadModel(a1Model);
    static_cast<t3k::Processor&>(*reference.processor()).loadModel(a1Model);
    refused.prepare(48000, 128, 2, 2);
    selected.setGpuRequested(true);
    {
      ScopedGpuAudioForce force(failure);
      require(force.engaged(), "Could not inject a GPU refusal");
      refused.release();
      refused.prepare(48000, 128, 2, 2);
      reference.prepare(48000, 128, 2, 2);
      require(selected.gpuStatus().requested && !selected.gpuStatus().pendingGpuSwitch &&
                  !selected.gpuStatus().gpuStages && !selected.latency_samples() &&
                  !selected.gpuStatus().problem.empty(),
              "Refused GPU prepare did not retain CPU and its reason");
      unsigned audibleBlocks = 0;
      for (unsigned block = 0; block < 32; ++block) {
        const auto actual = wetBlock(refused, block);
        require(actual == wetBlock(reference, block),
                "Refused GPU prepare changed wet CPU output");
        audibleBlocks += std::ranges::any_of(actual, [](float sample) {
          return std::abs(sample) > 1e-6f;
        });
      }
      require(audibleBlocks >= 24, "Refused GPU prepare rendered silence");
    }
  }
  std::cout << "preview GPU delay: A1/A2 measured Safer/Lower, CPU default, A1 toggle, session restore, "
               "220 serial and 220 concurrent edits, rate changes, " << callbacks.load()
            << " callbacks and four-slot teardown passed\n";
}

void checkPreviewRestoreV9(const char* a1Model) {
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
  using t3k::GpuDelayChoice;
  std::ifstream modelFile(a1Model, std::ios::binary);
  const std::vector<uint8_t> modelBytes{std::istreambuf_iterator<char>(modelFile), {}};
  require(!modelBytes.empty(), "V9 restore control needs a valid A1 model");

  // Three individually valid assets exceed the aggregate 128 MiB limit by
  // one byte. Replace the encoded payloads, retaining the real chain schema.
  t3k::Processor source;
  for (int i = 0; i < 3; ++i) source.loadCatalogAsset(modelBytes, true, true);
  source.setGpuRequested(true);
  require(source.setGpuDelayChoice(false, GpuDelayChoice::lower) &&
              source.setGpuDelayChoice(true, GpuDelayChoice::lower),
          "Could not make the rejected delay preferences");
  const auto smallState = source.serialize_plugin_state();
  constexpr std::size_t aggregateLimit = 128ULL * 1024 * 1024;
  std::vector<uint8_t> inflated(modelBytes);
  inflated.resize(aggregateLimit / 3 + 1, ' ');
  std::vector<uint8_t> oversized;
  oversized.reserve(smallState.size() + 3 * (inflated.size() - modelBytes.size()));
  std::size_t cursor = 0;
  for (int i = 0; i < 3; ++i) {
    const auto found = std::search(smallState.begin() + cursor, smallState.end(),
                                   modelBytes.begin(), modelBytes.end());
    require(found != smallState.end() && found - smallState.begin() >= 4,
            "Could not locate the serialized model payload");
    const auto offset = static_cast<std::size_t>(found - smallState.begin());
    require(smallState[offset - 4] == modelBytes.size() % 256,
            "Serialized model length was unexpected");
    oversized.insert(oversized.end(), smallState.begin() + cursor, smallState.begin() + offset - 4);
    const auto length = static_cast<uint32_t>(inflated.size());
    for (unsigned shift = 0; shift < 32; shift += 8)
      oversized.push_back(static_cast<uint8_t>(length >> shift));
    oversized.insert(oversized.end(), inflated.begin(), inflated.end());
    cursor = offset + modelBytes.size();
  }
  oversized.insert(oversized.end(), smallState.begin() + cursor, smallState.end());
  require(3 * inflated.size() > aggregateLimit,
          "Aggregate size control did not cross the rig limit");

  pulp::format::HeadlessHost host(createTone3000);
  auto& playing = static_cast<t3k::Processor&>(*host.processor());
  playing.loadCatalogAsset(modelBytes, true, false);
  auto firstSettings = playing.blockSettings(0).value();
  firstSettings.mix = .35f;
  require(playing.setBlockSettings(0, firstSettings), "Could not seed the undo history");
  auto secondSettings = firstSettings;
  secondSettings.output = .7f;
  require(playing.setBlockSettings(0, secondSettings) && playing.undoChain() &&
              playing.blockSettings(0)->mix == .35f &&
              playing.blockSettings(0)->output == firstSettings.output,
          "Could not seed distinguishable undo and redo history");
  const auto historyBefore = playing.historyAvailability();
  require(historyBefore.first && historyBefore.second,
          "Rejected-restore control needs both history directions");
  pulp::format::HeadlessHost cpuReference(createTone3000);
  auto& cpuRig = static_cast<t3k::Processor&>(*cpuReference.processor());
  cpuRig.loadCatalogAsset(modelBytes, true, false);
  require(cpuRig.setBlockSettings(0, *playing.blockSettings(0)),
          "Could not align the wet CPU reference settings");
  cpuReference.prepare(48000, 128, 2, 2);
  host.prepare(48000, 128, 2, 2);
  playing.setGpuRequested(true);
  host.release();
  host.prepare(48000, 128, 2, 2);
  require(playing.gpuStatus().gpuStages == 1 && playing.latency_samples() == 384,
          "Could not start the playing A1 GPU stage for restore rejection");
  playing.setGpuRequested(false);
  require(playing.setGpuDelayChoice(false, GpuDelayChoice::lower),
          "Could not set the pending A1 delay");
  pulp::audio::Buffer<float> warmInput(2, 128), warmActual(2, 128), warmReference(2, 128);
  pulp::format::ProcessContext warmContext;
  warmContext.sample_rate = 48000;
  warmContext.num_samples = 128;
  warmContext.process_mode = pulp::format::ProcessMode::Realtime;
  warmContext.render_speed_hint = pulp::format::RenderSpeedHint::Realtime;
  std::array<float, 384> warmLag{};
  std::size_t warmAt = 0;
  unsigned warmBlock = 0;
  bool warmWetStarted = false;
  const auto checkWet = [&] {
    for (unsigned i = 0; i < 128; ++i)
      warmInput.channel(0)[i] = warmInput.channel(1)[i] =
          .08f * std::sin((warmBlock * 128 + i) * .0193f);
    const auto started = std::chrono::steady_clock::now();
    const auto in = std::as_const(warmInput).view();
    auto actual = warmActual.view(), reference = warmReference.view();
    const bool validWindow = warmWetStarted ||
        t3k::NamStageTestAccess::stage(playing, 0).startupPadding() == 0;
    warmWetStarted = validWindow;
    host.process(actual, in, warmContext);
    cpuReference.process(reference, in, warmContext);
    double energy = 0, peakError = 0;
    for (unsigned i = 0; i < 128; ++i) {
      const float delayed = warmLag[warmAt];
      warmLag[warmAt] = warmReference.channel(0)[i];
      warmAt = (warmAt + 1) % warmLag.size();
      if (!validWindow) continue;
      const double wet = warmActual.channel(0)[i];
      energy += wet * wet;
      peakError = std::max(peakError, std::abs(wet - delayed));
    }
    if (validWindow)
      require(energy > 1e-8 && peakError < 1e-4,
              "Rejected aggregate restore lost the playing wet delay history");
    ++warmBlock;
    std::this_thread::sleep_until(started + std::chrono::milliseconds(4));
  };
  for (unsigned block = 0; block < 120; ++block) checkWet();
  const auto deliveredBefore = playing.gpuStatus().gpuBlocks;
  require(deliveredBefore > 50, "Rejected-restore control never delivered GPU wet audio");
  const auto before = playing.serialize_plugin_state();
  const auto generation = playing.restoreGeneration();
  const auto identity = playing.catalogReplaceTarget(0)->identity.lock();
  const auto assertUnchanged = [&] {
    const auto delay = playing.gpuDelayState();
    require(playing.serialize_plugin_state() == before &&
                playing.historyAvailability() == historyBefore &&
                playing.restoreGeneration() == generation &&
                playing.catalogReplaceTarget(0)->identity.lock() == identity &&
                playing.gpuStatus().pendingGpuSwitch && playing.gpuStatus().gpuStages == 1 &&
                playing.gpuStatus().gpuBlocks >= deliveredBefore &&
                playing.latency_samples() == 384 &&
                delay.a1 == GpuDelayChoice::lower && delay.a2 == GpuDelayChoice::safer,
            "Rejected aggregate restore changed the playing or pending state");
  };
  require(!playing.deserialize_plugin_state(oversized),
          "Host plugin-state restore accepted an oversized aggregate rig");
  assertUnchanged();
  checkWet();

  const auto preset = std::filesystem::temp_directory_path() /
      ("tone3000-v9-oversized-" + std::to_string(
          std::chrono::steady_clock::now().time_since_epoch().count()) + ".tonepreset");
  playing.savePreset(preset);
  std::ifstream presetFile(preset, std::ios::binary);
  const std::vector<uint8_t> smallPreset{std::istreambuf_iterator<char>(presetFile), {}};
  require(smallPreset.size() >= before.size() &&
              std::equal(before.rbegin(), before.rend(), smallPreset.rbegin()),
          "Preset did not embed the expected rig state");
  {
    std::ofstream output(preset, std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(smallPreset.data()),
                 static_cast<std::streamsize>(smallPreset.size() - before.size()));
    output.write(reinterpret_cast<const char*>(oversized.data()),
                 static_cast<std::streamsize>(oversized.size()));
  }
  bool refusedPreset = false;
  try { playing.loadPreset(preset); }
  catch (const std::runtime_error&) { refusedPreset = true; }
  std::filesystem::remove(preset);
  require(refusedPreset, "Preset restore accepted an oversized aggregate rig");
  assertUnchanged();
  checkWet();
  host.release();
  host.prepare(48000, 128, 2, 2);
  require(!playing.gpuStatus().gpuStages && !playing.latency_samples() &&
              !playing.gpuStatus().pendingGpuSwitch,
          "Rejected restore changed the engine selected by the next prepare");
  require(playing.undoChain() && playing.blockSettings(0)->mix != firstSettings.mix &&
              playing.redoChain() && playing.blockSettings(0)->mix == firstSettings.mix &&
              playing.redoChain() && playing.blockSettings(0)->output == secondSettings.output,
          "Rejected restore changed the saved undo or redo snapshots");

  // A download carries the generation alongside the weak asset identity.
  // A control-only restore keeps that identity but invalidates the download.
  const auto verifyStale = [&](bool presetRestore, bool modelStep) {
    const auto target = playing.catalogReplaceTarget(0).value();
    const auto beforeRestore = playing.restoreGeneration();
    if (presetRestore) {
      const auto path = std::filesystem::temp_directory_path() /
          ("tone3000-v9-preference-" + std::to_string(
              std::chrono::steady_clock::now().time_since_epoch().count()) + ".tonepreset");
      playing.savePreset(path);
      playing.loadPreset(path);
      std::filesystem::remove(path);
    } else {
      t3k::Processor preferences;
      preferences.loadCatalogAsset(modelBytes, true, false);
      require(preferences.setBlockSettings(0, *playing.blockSettings(0)),
              "Could not keep the host preference restore DSP-compatible");
      preferences.setGpuRequested(true);
      require(playing.deserialize_plugin_state(preferences.serialize_plugin_state()),
              "Preference-only host restore was refused");
    }
    require(playing.catalogReplaceTarget(0)->identity.lock() == target.identity.lock() &&
                playing.restoreGeneration() != beforeRestore,
            "Preference-only restore did not retain the playing model and advance control generation");
    bool refused = false;
    try {
      playing.loadCatalogAsset(modelBytes, true, false, target,
          {.model = modelStep ? "next catalog model" : "replacement"});
    } catch (const std::runtime_error&) { refused = true; }
    require(refused && playing.catalogReplaceTarget(0)->identity.lock() == target.identity.lock(),
            "A pre-restore catalog completion installed over a retained stage");
  };
  verifyStale(false, false);
  verifyStale(true, true);
  std::cout << "V9 rejected host/preset aggregate restore and stale catalog replacement/model step passed\n";
#else
  (void)a1Model;
  throw std::runtime_error("V9 restore control requires a preview build");
#endif
}

void checkPreviewRecallWetV9(const char* a1Model) {
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
  std::ifstream modelFile(a1Model, std::ios::binary);
  const std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(modelFile), {}};
  require(!bytes.empty(), "V9 wet recall needs A1 model bytes");
  pulp::format::HeadlessHost host(createTone3000), cpu(createTone3000), metadata(createTone3000);
  auto& playing = static_cast<t3k::Processor&>(*host.processor());
  playing.loadCatalogAsset(bytes, true, false);
  host.prepare(48000, 128, 2, 2);
  playing.setGpuRequested(true);
  host.release();
  host.prepare(48000, 128, 2, 2);
  require(playing.gpuStatus().gpuStages == 1 && playing.latency_samples() == 384,
          "V9 recall did not start A1 GPU with its reported latency");
  static_cast<t3k::Processor&>(*cpu.processor()).loadCatalogAsset(bytes, true, false);
  cpu.prepare(48000, 128, 2, 2);
  auto& metadataRig = static_cast<t3k::Processor&>(*metadata.processor());
  metadataRig.loadCatalogAsset(bytes, true, false, {}, {.tone = "New title"});
  metadataRig.setGpuRequested(true);
  const auto metadataState = metadata.save_state();
  const auto identity = playing.catalogReplaceTarget(0)->identity.lock();
  pulp::audio::Buffer<float> input(2, 128), actual(2, 128), reference(2, 128);
  pulp::format::ProcessContext context;
  context.sample_rate = 48000;
  context.num_samples = 128;
  context.process_mode = pulp::format::ProcessMode::Realtime;
  context.render_speed_hint = pulp::format::RenderSpeedHint::Realtime;
  std::array<float, 384> lag{};
  std::size_t lagAt = 0;
  uint64_t priorGpuBlocks = 0;
  bool wetStarted = false;
  for (unsigned block = 0; block < 160; ++block) {
    if (block == 90 || block == 100 || block == 101 || block == 111) {
      require(host.load_state(metadataState), "Metadata/preference recall was refused");
      require(playing.catalogReplaceTarget(0)->identity.lock() == identity &&
                  playing.latency_samples() == 384 && playing.gpuStatus().gpuStages == 1 &&
                  playing.gpuStatus().gpuBlocks >= priorGpuBlocks,
              "Metadata or repeated recall restarted the playing A1 GPU stage");
      if (block == 90) require(playing.blockNames(0).tone == "New title", "Metadata was lost");
      if (block == 111)
        require(!playing.gpuStatus().pendingGpuSwitch,
                "Recalling the original preference did not cancel a pending CPU request");
    }
    if (block == 110) {
      playing.setGpuRequested(false);
      require(playing.gpuStatus().pendingGpuSwitch && playing.latency_samples() == 384,
              "Cancelled GPU request changed the playing stage before recall");
    }
    for (unsigned i = 0; i < 128; ++i)
      input.channel(0)[i] = input.channel(1)[i] =
          .08f * std::sin((block * 128 + i) * .0193f);
    const auto started = std::chrono::steady_clock::now();
    const auto in = std::as_const(input).view();
    auto out = actual.view(), dry = reference.view();
    const bool validWindow = wetStarted ||
        t3k::NamStageTestAccess::stage(playing, 0).startupPadding() == 0;
    wetStarted = validWindow;
    host.process(out, in, context);
    cpu.process(dry, in, context);
    double energy = 0, peakError = 0;
    for (unsigned i = 0; i < 128; ++i) {
      const float delayed = lag[lagAt];
      lag[lagAt] = reference.channel(0)[i];
      lagAt = (lagAt + 1) % lag.size();
      if (!validWindow) continue;
      const double wet = actual.channel(0)[i];
      energy += wet * wet;
      peakError = std::max(peakError, std::abs(wet - delayed));
    }
    if (validWindow)
      require(energy > 1e-8 && peakError < 1e-4,
              "Metadata, repeated or cancelled recall lost aligned wet history");
    priorGpuBlocks = playing.gpuStatus().gpuBlocks;
    std::this_thread::sleep_until(started + std::chrono::milliseconds(4));
  }
  require(priorGpuBlocks > 100, "Wet recall control never delivered enough GPU blocks");

  // A genuine model change can start a fresh stage. On refusal, its newly
  // published CPU rig must carry zero latency and render its own wet signal.
  auto alternate = nlohmann::json::parse(bytes.begin(), bytes.end());
  alternate["weights"][0] = .125f;
  const auto text = alternate.dump();
  const std::vector<uint8_t> changed(text.begin(), text.end());
  pulp::format::HeadlessHost replacement(createTone3000), changedCpu(createTone3000);
  auto& newRig = static_cast<t3k::Processor&>(*replacement.processor());
  newRig.loadCatalogAsset(changed, true, false);
  newRig.setGpuRequested(true);
  static_cast<t3k::Processor&>(*changedCpu.processor()).loadCatalogAsset(changed, true, false);
  changedCpu.prepare(48000, 128, 2, 2);
  {
    pulp::gpu_audio::ScopedGpuAudioForce force(pulp::gpu_audio::GpuAudioForce::Unavailable);
    require(force.engaged() && host.load_state(replacement.save_state()),
            "Could not force the new-model GPU refusal");
    require(!playing.gpuStatus().gpuStages && !playing.latency_samples() &&
                playing.gpuStatus().cpuStages == 1,
            "Refused replacement published its new CPU rig before zero latency");
  }
  unsigned audible = 0;
  for (unsigned block = 0; block < 64; ++block) {
    for (unsigned i = 0; i < 128; ++i)
      input.channel(0)[i] = input.channel(1)[i] =
          .08f * std::sin((block * 128 + i) * .017f);
    const auto in = std::as_const(input).view();
    auto out = actual.view(), dry = reference.view();
    host.process(out, in, context);
    changedCpu.process(dry, in, context);
    if (block < 32) continue;
    double peakError = 0, energy = 0;
    for (unsigned i = 0; i < 128; ++i) {
      peakError = std::max(peakError, std::abs(static_cast<double>(actual.channel(0)[i]) -
                                               reference.channel(0)[i]));
      energy += static_cast<double>(actual.channel(0)[i]) * actual.channel(0)[i];
    }
    // The output high-pass retains the prior playing history across a model
    // change; a fresh CPU processor cannot be sample-exact immediately.
    require(energy > 1e-8 && peakError < .01 && !playing.latency_samples(),
            "Refused new-model restore was silent, delayed or changed its wet CPU output");
    audible += std::ranges::any_of(actual.channel(0), [](float value) {
      return std::abs(value) > 1e-6f;
    });
  }
  require(audible >= 24, "Refused new-model restore stayed silent");

  // Merge alignment remains in the in-memory rig after the merge is removed,
  // but the inactive offset is not part of the saved branch state.
  pulp::format::HeadlessHost branched(createTone3000);
  auto& branch = static_cast<t3k::Processor&>(*branched.processor());
  const std::array<uint8_t, 12> emptyBranch{'T','3','R','8', 0,0,0,0, 1,0,0,0};
  require(branch.deserialize_plugin_state(emptyBranch), "Could not seed the branched recall");
  branch.loadCatalogAsset(bytes, true, true);
  require(branch.createMerge(0) && branch.setMergeAlignment({true, .75f}) &&
              branch.removeMerge() && branch.chainRouting().branched &&
              !branch.chainRouting().merged,
          "Could not retain an inactive merge offset");
  branched.prepare(48000, 128, 2, 2);
  const auto branchState = branched.save_state();
  const auto branchIdentity = branch.catalogReplaceTarget(0)->identity.lock();
  require(branched.load_state(branchState) &&
              branch.catalogReplaceTarget(0)->identity.lock() == branchIdentity &&
              branched.save_state() == branchState,
          "Inactive merge offset restarted a prepared branched stage");
  pulp::format::HeadlessHost freshBranch(createTone3000);
  auto& fresh = static_cast<t3k::Processor&>(*freshBranch.processor());
  require(freshBranch.load_state(branchState) && branch.createMerge(0) &&
              fresh.createMerge(0),
          "Could not recreate the merge after branch recall");
  const auto recalledAlignment = branch.mergeAlignment();
  const auto freshAlignment = fresh.mergeAlignment();
  require(recalledAlignment && freshAlignment &&
              recalledAlignment->enabled == freshAlignment->enabled &&
              recalledAlignment->offset == freshAlignment->offset &&
              recalledAlignment->offset == .5f,
          "Branch recall retained an unsaved inactive merge offset");
  std::cout << "V9 metadata/repeated/cancelled and inactive-merge recall kept DSP history; "
               "refused new model used CPU\n";
#else
  (void)a1Model;
  throw std::runtime_error("V9 wet recall requires a preview build");
#endif
}

void checkA2PreviewProbe(bool requireMatched) {
#if T3K_HAS_A2_PROVIDER_API && defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
  const auto bytes = t3k::fixtures::a2SignalBytes();
  const auto document = nlohmann::json::parse(bytes.begin(), bytes.end());
  auto cpu = nam::get_dsp(document);
  require(cpu != nullptr, "A2 preview probe needs a CPU model");
  bool matchedRecord = false;
  for (const auto kind : {t3k::A2CalibrationKind::Lite, t3k::A2CalibrationKind::Full}) {
    const auto id = t3k::currentA2RecordId(kind);
    const auto digest = t3k::a2::previewDigest(id);
    const bool hasResource = !digest.empty() &&
        t3k::loadA2CalibrationResource(kind).status == t3k::A2CalibrationResourceStatus::Loaded;
    if (!digest.empty())
      require(hasResource, "A pinned preview record was not loaded from this bundle");
    matchedRecord |= hasResource;
    std::array<t3k::A2GpuLease, t3k::A2GpuLease::capacity> occupied;
    if (hasResource) {
      for (auto& lease : occupied) {
        lease = t3k::A2GpuLease::acquire();
        require(static_cast<bool>(lease), "Could not reserve all A2 slots for passive probe control");
      }
      require(!t3k::A2GpuLease::acquire(), "Passive probe control left an A2 slot free");
    }
    t3k::a2::Host probe;
    probe.select(t3k::a2::SelectedTier{
        kind == t3k::A2CalibrationKind::Lite ? t3k::A2Model::Kind::Lite
                                             : t3k::A2Model::Kind::Full, 0});
    // Empty model bytes are the passive control-thread path. It may parse a
    // pinned record, but cannot acquire a stream or submit a timing job.
    const auto node = probe.prepare(48000, 128, kind == t3k::A2CalibrationKind::Lite ? 0.0f : 1.0f,
                                    *cpu, {}, t3k::a2::providerConfig, nullptr, false);
    const auto status = probe.status(nullptr);
    require(!node && !probe.admitted() && probe.admissionId().empty() &&
                !status.providerActive && status.worker == t3k::A2WorkerMode::none,
            "Passive A2 record probe created a GPU node, provider or timing job");
    if (hasResource)
      require(status.previewMeasured && status.eligible,
              "Passive probe did not read the matching real record without acquiring a slot");
    else
      require(!status.eligible && !status.providerActive,
              "Unmeasured A2 tier claimed passive GPU admission");
  }
  if (requireMatched)
    require(matchedRecord, "Matching-Mac preview probe did not find a bundled real record");
  pulp::format::HeadlessHost host(createTone3000);
  auto& rig = static_cast<t3k::Processor&>(*host.processor());
  rig.loadCatalogAsset(bytes, true, false);
  auto lite = rig.blockSettings(0).value();
  lite.modelSize = 0.0f;
  require(rig.setBlockSettings(0, lite), "Could not select Lite for matching preview probe");
#if defined(T3K_TEST_A2_PREVIEW_AUDIT) && T3K_TEST_A2_PREVIEW_AUDIT
  const auto readsBeforeHost = t3k::a2_preview_test_audit::recordReads.load();
#endif
  // A host may prepare its maximum size and then deliver smaller callbacks.
  // Preview must probe the observed 128-frame cell, not only the 512 maximum.
  host.prepare(48000, 512, 2, 2);
  require(!rig.gpuStatus().requested && rig.gpuStatus().cpuStages == 1 &&
              !rig.gpuStatus().gpuStages && !rig.latency_samples(),
          "Measured A2 used the GPU while the toggle was off");
#if defined(T3K_TEST_A2_PREVIEW_AUDIT) && T3K_TEST_A2_PREVIEW_AUDIT
  const auto readsBeforeAudio = t3k::a2_preview_test_audit::recordReads.load();
  if (matchedRecord)
    require(readsBeforeAudio > readsBeforeHost,
            "Host preparation did not passively read a matching record");
#endif
  std::exception_ptr audioError;
  std::thread audio([&] {
#if defined(T3K_TEST_A2_PREVIEW_AUDIT) && T3K_TEST_A2_PREVIEW_AUDIT
    t3k::a2_preview_test_audit::audioCallback = true;
#endif
    try {
      pulp::audio::Buffer<float> input(2, 128), output(2, 128);
      const auto in = std::as_const(input).view();
      auto out = output.view();
      pulp::format::ProcessContext context;
      context.sample_rate = 48000;
      context.num_samples = 128;
      context.process_mode = pulp::format::ProcessMode::Realtime;
      context.render_speed_hint = pulp::format::RenderSpeedHint::Realtime;
      for (unsigned callback = 0; callback < 512; ++callback) {
        PreviewAudioCallbackScope callbackScope;
        host.process(out, in, context);
      }
    } catch (...) { audioError = std::current_exception(); }
#if defined(T3K_TEST_A2_PREVIEW_AUDIT) && T3K_TEST_A2_PREVIEW_AUDIT
    t3k::a2_preview_test_audit::audioCallback = false;
#endif
  });
  audio.join();
  if (audioError) std::rethrow_exception(audioError);
#if defined(T3K_TEST_A2_PREVIEW_AUDIT) && T3K_TEST_A2_PREVIEW_AUDIT
  require(t3k::a2_preview_test_audit::recordReads.load() == readsBeforeAudio &&
              t3k::a2_preview_test_audit::audioRecordReads.load() == 0 &&
              previewAudioAllocations.load(std::memory_order_relaxed) == 0,
          "A2 audio callback read a record or allocated");
#endif
  if (matchedRecord)
    require(rig.gpuStatus().previewA2Measured && rig.gpuStatus().available,
            "Observed 128-frame cell was not measured after 512-frame host preparation");
  const auto fullId = t3k::currentA2RecordId(t3k::A2CalibrationKind::Full);
  if (t3k::a2::previewDigest(fullId).empty()) {
    auto settings = rig.blockSettings(0).value();
    settings.modelSize = 1.0f;
    require(rig.setBlockSettings(0, settings), "Could not select unmeasured A2 Full");
    rig.setGpuRequested(true);
    const auto status = rig.gpuStatus();
    require(status.requested && status.cpuStages == 1 && !status.gpuStages &&
                !rig.latency_samples() && !status.problem.empty() &&
                status.problem.find("CPU") != std::string::npos,
            "Unmeasured A2 Full did not keep the toggle usable with a plain CPU reason");
    if (!t3k::a2::previewDigest(t3k::currentA2RecordId(t3k::A2CalibrationKind::Lite)).empty())
      require(status.a2Refusal == "preview_full_not_measured",
              "Unmeasured Full did not report its exact CPU fallback reason");
  }
  host.release();
  std::cout << "A2 passive probe, CPU default and unmeasured-tier fallback passed; matched_record="
            << matchedRecord;
#if defined(T3K_TEST_A2_PREVIEW_AUDIT) && T3K_TEST_A2_PREVIEW_AUDIT
  std::cout << " record_reads=" << t3k::a2_preview_test_audit::recordReads.load()
            << " audio_record_reads=" << t3k::a2_preview_test_audit::audioRecordReads.load();
#endif
  std::cout << '\n';
#else
  (void)requireMatched;
  throw std::runtime_error("A2 preview probe requires a preview build with the A2 provider");
#endif
}

void checkA2PreviewWetMatched(std::string_view wetMutant = {}) {
#if T3K_HAS_A2_PROVIDER_API && defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
  require(wetMutant.empty() || wetMutant == "silent-first-fallback" ||
              wetMutant == "silent-first-warming" || wetMutant == "silent-first-reserve" ||
              wetMutant == "reset-reserve-history", "Unknown A2 wet-output mutant");
  using t3k::GpuDelayChoice;
  const auto bytes = t3k::fixtures::a2SignalBytes();
  const auto identity = t3k::currentA2RecordId(t3k::A2CalibrationKind::Full);
  require(!t3k::a2::previewDigest(identity).empty(),
          "Wet A2 replay requires the matching M3 Full record");
  const auto document = nlohmann::json::parse(bytes.begin(), bytes.end());
  auto cpuModel = nam::get_dsp(document);
  require(cpuModel != nullptr, "Consent control needs a real CPU model");
  const auto consentControl = [&](bool occupied) {
    std::array<t3k::A2GpuLease, t3k::A2GpuLease::capacity> leases;
    if (occupied)
      for (auto& lease : leases) {
        lease = t3k::A2GpuLease::acquire();
        require(static_cast<bool>(lease), "Could not occupy A2 slots for consent control");
      }
    t3k::a2::Host refused;
    refused.select(t3k::a2::SelectedTier{t3k::A2Model::Kind::Full, 1});
    auto config = t3k::a2::providerConfig;
    config.lead = t3k::gpuLeadBlocks(true, GpuDelayChoice::safer);
    const auto node = refused.prepare(48000, 128, 1.0f, *cpuModel, bytes, config, nullptr, false);
    const auto status = refused.status(nullptr);
    require(!node && !refused.admitted() && refused.admissionId().empty() &&
                status.reason == "no_record" && !status.providerActive &&
                status.worker == t3k::A2WorkerMode::none,
            "Non-empty A2 model reached a lease, factory or worker without consent");
  };
  consentControl(false);
  consentControl(true);
  {
    t3k::a2::Host admitted;
    admitted.select(t3k::a2::SelectedTier{t3k::A2Model::Kind::Full, 1});
    auto config = t3k::a2::providerConfig;
    config.lead = t3k::gpuLeadBlocks(true, GpuDelayChoice::safer);
    auto node = admitted.prepare(48000, 128, 1.0f, *cpuModel, bytes, config, nullptr, true);
    require(node && admitted.admitted() && admitted.status(node.get()).providerActive,
            "Matching model with consent did not reach the A2 provider");
  }
  t3k::NamStage cpu, lower, safer;
  for (auto* stage : {&cpu, &lower, &safer}) stage->load(bytes);
  cpu.prepare(48000, 128, 1.0f);
  auto lowerConfig = t3k::a2::providerConfig;
  lowerConfig.lead = t3k::gpuLeadBlocks(true, GpuDelayChoice::lower);
  lower.prepare(48000, 128, 1.0f, bytes, 48000, lowerConfig,
                false, false, 128, nullptr, 2, true);
  std::cout << "M3 Full Lower: prepared=" << lower.a2Prepared()
            << " latency=" << lower.latencySamples()
            << " reason=" << lower.a2Status().reason
            << " (direct refusal has no reserve; Processor carries a 512-sample CPU reserve)\n";
  require(!lower.a2Prepared() && lower.latencySamples() == 0 &&
              lower.a2Status().reason == "preview_delay_unavailable",
          "M3 Full Lower did not refuse the measured 48 kHz/128 cell on CPU");
  auto saferConfig = t3k::a2::providerConfig;
  saferConfig.lead = t3k::gpuLeadBlocks(true, GpuDelayChoice::safer);
  safer.prepare(48000, 128, 1.0f, bytes, 48000, saferConfig,
                false, false, 128, nullptr, 2, true);
  require(safer.a2Prepared() && safer.latencySamples() == 768 &&
              safer.a2Status().eligible && safer.a2Status().providerActive,
          "M3 Full Safer did not admit the measured 48 kHz/128 cell");
  t3k::GpuRigProtection cpuProtection, lowerProtection, saferProtection;
  std::array<float, 768> lag{};
  std::size_t lagAt = 0;
  double delayedError = 0, dryError = 0, wetEnergy = 0;
  unsigned refusedWetBlocks = 0;
  std::uint64_t priorSaferStamp = 0, gpuBeforeForcedGap = 0, gpuAtForcedGap = 0;
  std::uint64_t fallbackBeforeFinalLiveBlock = 0;
  unsigned protectedWetWindows = 0;
  bool sawWarmingLabel = false, sawReserveLabel = false;
  int firstQueuedTailBlock = -1;
  bool reserveGpuCaptured = false;
  std::uint64_t gpuAtReserve = 0;
  bool mutatedWarming = false, mutatedReserve = false;
  unsigned firstFullWindow = 640;
  for (unsigned block = 0; block < 640; ++block) {
    for (unsigned i = 0; i < 128; ++i) {
      const auto sample = .08f * std::sin((block * 128 + i) * .017f);
      cpu.input()[i] = lower.input()[i] = safer.input()[i] = sample;
    }
    const auto started = std::chrono::steady_clock::now();
    const auto stamp = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(started.time_since_epoch()).count());
    if (block == 399) {
      const auto before = safer.gpuDelivery();
      gpuBeforeForcedGap = before.gpu_blocks;
      fallbackBeforeFinalLiveBlock = before.cpu_fallback_blocks;
    }
    if (block == 400) {
      const auto immediatelyBeforeGap = safer.a2CallbackDelivery();
      gpuAtForcedGap = immediatelyBeforeGap.gpuBlocks;
      require(immediatelyBeforeGap.live && !immediatelyBeforeGap.protectedAudio &&
                  immediatelyBeforeGap.gpuBlocks > gpuBeforeForcedGap &&
                  immediatelyBeforeGap.fallbackBlocks == fallbackBeforeFinalLiveBlock,
              "Full Safer was not delivering live GPU audio at the injected callback");
    }
    const auto callbackStamp = block == 400 ? priorSaferStamp + 1 : stamp;
    safer.beginA2Callback(callbackStamp, 128, true, true, false);
    if (block == 400)
      require(safer.a2CallbackDelivery().protectedAudio &&
                  !safer.a2CallbackDelivery().live &&
                  !t3k::NamStageTestAccess::a2MaySubmit(safer),
              "Forced callback gap did not immediately protect the A2 stream");
    priorSaferStamp = callbackStamp;
    const auto* reference = cpu.process(128, cpuProtection, 128);
    const auto* refused = lower.process(128, lowerProtection, 128);
    const bool validWindow = safer.startupPadding() == 0;
    if (validWindow && firstFullWindow == 640) firstFullWindow = block;
    const bool reservePlayed = t3k::NamStageTestAccess::reserveSelected(safer);
    const bool warmingRendered = validWindow && !reservePlayed &&
        t3k::NamStageTestAccess::warmingBeforeRender(safer);
    if (reservePlayed && !mutatedReserve && wetMutant == "reset-reserve-history")
      t3k::NamStageTestAccess::resetReserveHistory(safer);
    const auto gpuBeforeSaferRender = safer.gpuDelivery().gpu_blocks;
    const auto* admitted = safer.process(128, saferProtection, 128);
    if (block == 0 || block == 1 || block == 10 || block == 50 ||
        block == 100 || block == 200) {
      const auto status = safer.a2Status();
      const auto delivery = safer.gpuDelivery();
      std::cout << "M3 Full callback " << block << ": provider=" << status.providerActive
                << " reason=" << status.reason << " worker=" << static_cast<int>(status.worker)
                << " early=" << status.earlyCallback.observed_ns << "/"
                << status.earlyCallback.required_ns << " GPU=" << delivery.gpu_blocks
                << " fallback=" << delivery.cpu_fallback_blocks << '\n';
    }
    bool refusedWet = false;
    double windowEnergy = 0, windowPeakError = 0;
    for (unsigned i = 0; i < 128; ++i) {
      require(refused[i] == reference[i],
              "Refused Lower changed the undelayed wet CPU waveform");
      refusedWet |= std::abs(refused[i]) > 1e-6f;
      const float delayed = lag[lagAt];
      lag[lagAt] = reference[i];
      lagAt = (lagAt + 1) % lag.size();
      if (!validWindow) continue;
      float observed = admitted[i];
      if (warmingRendered && !mutatedWarming &&
          wetMutant == "silent-first-warming") observed = 0;
      if (reservePlayed && !mutatedReserve && wetMutant == "silent-first-reserve") observed = 0;
      const double aligned = static_cast<double>(observed) - delayed;
      const double unaligned = static_cast<double>(observed) - reference[i];
      delayedError += aligned * aligned;
      dryError += unaligned * unaligned;
      wetEnergy += static_cast<double>(observed) * observed;
      windowEnergy += static_cast<double>(observed) * observed;
      windowPeakError = std::max(windowPeakError, std::abs(aligned));
    }
    if (warmingRendered && !mutatedWarming && wetMutant == "silent-first-warming") {
      require(warmingRendered && !reservePlayed,
              "Warming mutant did not target rendered warming audio");
      std::cout << "Injected silence into rendered warming block " << block << '\n';
    }
    if (reservePlayed && !mutatedReserve && wetMutant == "silent-first-reserve")
      std::cout << "Injected silence into rendered reserve block " << block << '\n';
    if (validWindow)
      require(windowEnergy > 1e-8 && windowPeakError < 1e-4,
              "A2 Full post-priming wet window was silent or lost its delay history");
    if (warmingRendered) mutatedWarming = true;
    if (reservePlayed) mutatedReserve = true;
    if (block >= 400) {
      const auto delivery = safer.a2CallbackDelivery();
      require(delivery.protectedAudio && !delivery.live &&
                  !t3k::NamStageTestAccess::a2MaySubmit(safer),
              "Full Safer resumed timed GPU submission after the forced callback gap");
      if (firstQueuedTailBlock < 0 && delivery.gpuBlocks > gpuAtForcedGap) {
        firstQueuedTailBlock = static_cast<int>(block);
        std::cout << "M3 Full queued tail first block " << block
                  << ": GPU " << gpuAtForcedGap << " -> " << delivery.gpuBlocks
                  << ", fallback " << delivery.fallbackBlocks
                  << ", protected=" << delivery.protectedAudio
                  << ", live=" << delivery.live
                  << ", new timed submissions allowed="
                  << t3k::NamStageTestAccess::a2MaySubmit(safer) << '\n';
      }
      t3k::Processor::GpuStatus pathStatus{};
      pathStatus.requested = true;
      pathStatus.latencySamples = safer.latencySamples();
      pathStatus.dropoutBlocks = saferProtection.dropouts.load();
      pathStatus.noteA2Path(safer);
      const auto stageStatus = safer.a2Status();
      pathStatus.noteA2(stageStatus, 0);
      pathStatus.addGpuStage(safer.gpuTransportStatus(), safer.gpuDelivery(), &stageStatus);
      const auto label = t3k::describeGpuStatus(pathStatus, t3k::GpuStatusDetail::Summary);
      if (!reservePlayed) {
        require(pathStatus.a2QueuedGpuTail && !pathStatus.a2CpuReserve,
                "Warming wet output was labeled as the completed CPU reserve");
        require(label.starts_with("GPU + CPU fallback"),
                "Warming A2 tail claimed CPU-only audio");
        sawWarmingLabel = true;
      } else {
        require(pathStatus.a2CpuReserve && !pathStatus.a2QueuedGpuTail,
                "Played CPU reserve was labeled as a queued GPU tail");
        require(label.starts_with("CPU fallback"),
                "Completed A2 reserve did not report CPU fallback");
        require(delivery.gpuBlocks == gpuBeforeSaferRender,
                "GPU output was selected during the first CPU reserve render");
        sawReserveLabel = true;
        if (!reserveGpuCaptured) {
          reserveGpuCaptured = true;
          gpuAtReserve = gpuBeforeSaferRender;
        } else require(delivery.gpuBlocks == gpuAtReserve,
                     "GPU output selection continued after the CPU reserve took over");
      }
    }
    refusedWetBlocks += refusedWet;
    protectedWetWindows += block >= 400;
    if (block == 399) {
      require(safer.gpuDelivery().gpu_blocks > gpuBeforeForcedGap &&
                  safer.gpuDelivery().cpu_fallback_blocks == fallbackBeforeFinalLiveBlock &&
                  safer.gpuDelivery().gpu_blocks >= 300 &&
                  !t3k::NamStageTestAccess::reserveSelected(safer),
              "Full Safer did not deliver GPU audio before the forced late callback");
    }
    std::this_thread::sleep_until(started + std::chrono::milliseconds(4));
  }
  const auto delivered = safer.gpuDelivery();
  require(firstFullWindow == 6, "A2 Full wet check skipped the first delayed reference window");
  require(wetMutant != "silent-first-warming" || mutatedWarming,
          "Warming mutant never reached a rendered warming block");
  std::cout << "M3 Full wet diagnostic: GPU " << delivered.gpu_blocks
            << " (at stop " << gpuAtForcedGap << ", queued tail "
            << (delivered.gpu_blocks >= gpuAtForcedGap
                    ? delivered.gpu_blocks - gpuAtForcedGap : 0) << ", first block "
            << firstQueuedTailBlock << ", new timed submissions allowed 0)"
            << ", CPU fallback " << delivered.cpu_fallback_blocks
            << ", refused wet " << refusedWetBlocks << ", energy " << wetEnergy
            << ", aligned error " << delayedError << ", dry error " << dryError
            << ", reason " << safer.a2Status().reason << '\n';
  require(refusedWetBlocks >= 300 && delivered.gpu_blocks > 0 && wetEnergy > 1e-5 &&
              delayedError < dryError * .9,
          "Admitted Safer did not deliver aligned, non-dry GPU wet audio");
  const auto forcedLate = safer.a2Status().earlyCallback;
  require(protectedWetWindows == 240 && forcedLate.observed_ns == 1 &&
              forcedLate.required_ns > 1 && delivered.gpu_blocks >= gpuAtForcedGap &&
              sawWarmingLabel && sawReserveLabel && reserveGpuCaptured &&
              delivered.gpu_blocks == gpuAtReserve &&
              t3k::NamStageTestAccess::reserveSelected(safer) &&
              saferProtection.protectedCpuBlocks.load() > 0,
          "Full Safer did not move from delivered GPU audio to protected CPU reserve");
  // Lite Lower is admitted at this M3 cell but can miss a deadline before
  // an injected callback. Check its honest GPU-or-CPU path and every wet
  // window without assuming a particular scheduling outcome.
  t3k::NamStage liteCpu, liteLower;
  liteCpu.load(bytes);
  liteLower.load(bytes);
  liteCpu.prepare(48000, 128, 0.0f);
  auto liteConfig = t3k::a2::providerConfig;
  liteConfig.lead = t3k::gpuLeadBlocks(true, GpuDelayChoice::lower);
  liteLower.prepare(48000, 128, 0.0f, bytes, 48000, liteConfig,
                    false, false, 128, nullptr, 2, true);
  require(liteLower.a2Prepared() && liteLower.latencySamples() == 512,
          "M3 Lite Lower was not admitted with its 512-sample reserve");
  t3k::GpuRigProtection liteCpuProtection, liteProtection;
  std::array<float, 512> liteLag{};
  std::size_t liteAt = 0;
  unsigned liteWetWindows = 0, handoffExtra = 0;
  bool mutatedFallback = false, fallbackStagedForRender = false;
  int stagedFallbackBlock = -1;
  std::uint64_t litePriorStamp = 0;
  unsigned firstLiteWindow = 464;
  decltype(liteLower.a2CallbackDelivery()) liteTerminal{};
  bool liteTerminalReady = false, liteTerminalReserve = false;
  std::uint64_t liteTerminalProtected = 0;
  for (unsigned block = 0; block < 464; ++block) {
    if (block >= 400) {
      const auto delivery = liteLower.a2CallbackDelivery();
      const bool reserve = t3k::NamStageTestAccess::reserveSelected(liteLower);
      const auto protectedBlocks = liteProtection.protectedCpuBlocks.load();
      if ((delivery.live && (wetMutant != "silent-first-fallback" || mutatedFallback)) ||
          (reserve && protectedBlocks > 0 &&
           (wetMutant != "silent-first-fallback" || mutatedFallback))) {
        liteTerminal = delivery;
        liteTerminalReserve = reserve;
        liteTerminalProtected = protectedBlocks;
        liteTerminalReady = true;
        break;
      }
    }
    for (unsigned i = 0; i < 128; ++i)
      liteCpu.input()[i] = liteLower.input()[i] =
          .08f * std::sin((block * 128 + i) * .017f);
    const auto started = std::chrono::steady_clock::now();
    const auto actualStamp = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(started.time_since_epoch()).count());
    const auto callbackStamp = block == 400 && wetMutant == "silent-first-fallback" &&
        !mutatedFallback ? litePriorStamp + 1 : actualStamp;
    liteLower.beginA2Callback(callbackStamp, 128, true, true, false);
    litePriorStamp = callbackStamp;
    const auto* dry = liteCpu.process(128, liteCpuProtection, 128);
    const bool validWindow = liteLower.startupPadding() == 0;
    if (validWindow && firstLiteWindow == 464) firstLiteWindow = block;
    const bool renderStagedFallback = validWindow && fallbackStagedForRender &&
        !t3k::NamStageTestAccess::reserveSelected(liteLower);
    const int renderedFromBlock = stagedFallbackBlock;
    const auto fallbackBefore = liteLower.gpuDelivery().cpu_fallback_blocks;
    const auto* wet = liteLower.process(128, liteProtection, 128);
    fallbackStagedForRender = liteLower.gpuDelivery().cpu_fallback_blocks > fallbackBefore;
    if (fallbackStagedForRender) stagedFallbackBlock = static_cast<int>(block);
    const bool firstFallback = renderStagedFallback && !mutatedFallback;
    double energy = 0, peakError = 0;
    for (unsigned i = 0; i < 128; ++i) {
      const float delayed = liteLag[liteAt];
      liteLag[liteAt] = dry[i];
      liteAt = (liteAt + 1) % liteLag.size();
      if (!validWindow) continue;
      const double value = firstFallback && wetMutant == "silent-first-fallback" ? 0.0 : wet[i];
      energy += value * value;
      peakError = std::max(peakError, std::abs(value - delayed));
    }
    if (firstFallback && wetMutant == "silent-first-fallback") {
      require(renderedFromBlock == static_cast<int>(block) - 1 && renderStagedFallback,
              "Lite fallback mutant did not target rendered staged audio");
      std::cout << "Injected silence into rendered Lite fallback block " << block
                << " (selected at " << renderedFromBlock << ")\n";
    }
    if (validWindow) {
      require(energy > 1e-8 && peakError < 1e-4,
              "A2 Lite Lower GPU-or-CPU window was silent or lost its delay history");
      ++liteWetWindows;
    }
    if (firstFallback) mutatedFallback = true;
    handoffExtra += block >= 400;
    std::this_thread::sleep_until(started + std::chrono::milliseconds(4));
  }
  if (!liteTerminalReady) {
    liteTerminal = liteLower.a2CallbackDelivery();
    liteTerminalReserve = t3k::NamStageTestAccess::reserveSelected(liteLower);
    liteTerminalProtected = liteProtection.protectedCpuBlocks.load();
  }
  const auto liteDelivery = liteLower.gpuDelivery();
  require(firstLiteWindow == 4, "A2 Lite wet check skipped the first delayed reference window");
  const auto liteStatus = liteLower.a2Status();
  std::cout << "M3 Lite Lower actual path: GPU " << liteDelivery.gpu_blocks
            << ", fallback " << liteDelivery.cpu_fallback_blocks
            << ", protected " << liteTerminalProtected
            << ", reserve " << liteTerminalReserve << ", live " << liteTerminal.live
            << ", extra " << handoffExtra << ", reason " << liteStatus.reason << '\n';
  require(liteWetWindows >= 300 &&
              ((liteTerminal.live && liteTerminal.gpuBlocks > 0) ||
               (liteTerminalReserve && liteTerminalProtected > 0 &&
                !liteStatus.reason.empty())),
          "Lite Lower status did not describe its rendered GPU or protected CPU path");
  require(wetMutant != "silent-first-fallback" || mutatedFallback,
          "The Lite Lower fallback mutant never reached a valid fallback window");
  std::cout << "M3 Full wet preview: Safer GPU blocks " << delivered.gpu_blocks
            << ", Lower CPU wet blocks " << refusedWetBlocks
            << ", aligned error " << delayedError << ", dry error " << dryError
            << "; Full Safer protected windows " << protectedWetWindows
            << "; Lite Lower GPU-or-CPU wet windows " << liteWetWindows << '\n';
#else
  throw std::runtime_error("Wet A2 replay requires a preview provider build");
#endif
}

int main(int argc, char** argv) {
  if ((argc == 2 || argc == 3) && std::string_view(argv[1]) == "--verify-a2-preview-wet-matched") {
    try {
      checkA2PreviewWetMatched(argc == 3 ? std::string_view(argv[2]) : std::string_view{});
      return 0;
    } catch (const std::exception& error) {
      std::cerr << error.what() << '\n';
      return 1;
    }
  }
  if (argc == 2 && (std::string_view(argv[1]) == "--verify-a2-preview-probe" ||
                    std::string_view(argv[1]) == "--verify-a2-preview-probe-matched")) {
    try {
      checkA2PreviewProbe(std::string_view(argv[1]) == "--verify-a2-preview-probe-matched");
      return 0;
    } catch (const std::exception& error) {
      std::cerr << error.what() << '\n';
      return 1;
    }
  }
  if ((argc == 3 || argc == 4) && std::string_view(argv[1]) == "--verify-gpu-delay-preview") {
    try {
      checkPreviewGpuDelay(argv[2], argc == 4 ? std::string_view(argv[3]) : std::string_view{});
      return 0;
    } catch (const std::exception& error) {
      std::cerr << error.what() << '\n';
      return 1;
    }
  }
  if (argc == 3 && std::string_view(argv[1]) == "--verify-preview-restore-v9") {
    try {
      checkPreviewRestoreV9(argv[2]);
      return 0;
    } catch (const std::exception& error) {
      std::cerr << error.what() << '\n';
      return 1;
    }
  }
  if (argc == 3 && std::string_view(argv[1]) == "--verify-preview-recall-wet-v9") {
    try {
      checkPreviewRecallWetV9(argv[2]);
      return 0;
    } catch (const std::exception& error) {
      std::cerr << error.what() << '\n';
      return 1;
    }
  }
  if (argc == 2 && std::string_view(argv[1]) == "--check-branch-input") {
    try {
      checkBranchInput();
      std::cout << "Branch input, metering and state checks passed at 44.1, 48 and 96 kHz.\n";
      return 0;
    } catch (const std::exception& error) {
      std::cerr << error.what() << '\n';
      return 1;
    }
  }

  if (argc == 3 && (std::string_view(argv[1]) == "--verify-gpu-eligibility" ||
                    std::string_view(argv[1]) == "--verify-gpu-double-miss" ||
                    std::string_view(argv[1]) == "--verify-gpu-opt-out")) {
    try {
      if (std::string_view(argv[1]) == "--verify-gpu-opt-out") checkGpuOptOut(argv[2]);
      else if (std::string_view(argv[1]) == "--verify-gpu-double-miss") checkGpuDoubleMiss(argv[2]);
      else {
        checkGpuPreferenceState(argv[2]);
        checkA2GpuPreference();
        checkGpuEligibility(argv[2]);
      }
      return 0;
    } catch (const std::exception& error) {
      std::cerr << error.what() << '\n';
      return 1;
    }
  }

  if (argc == 3 && std::string_view(argv[1]) == "--verify-gpu-host-rates") {
    try {
      // The host adds one conversion delay to the serial GPU delay. Check
      // each boundary independently so equal and opposite errors cannot cancel.
      // Only the five restored-rig rows below go to check-gpu-rates.py.
      for (const auto [rate, conversion, added] : {
               std::array{44100, 29, 353}, std::array{48000, 0, 384},
               std::array{96000, 76, 768}, std::array{88200, 42, 0}}) {
        pulp::format::HeadlessHost single(createTone3000);
        auto& rig = static_cast<t3k::Processor&>(*single.processor());
        single.prepare(rate, 128, 2, 2);
        require(rig.latency_samples() == conversion, "Incorrect empty host conversion delay");
        rig.loadModel(argv[2]);
        const auto initial = rig.gpuStatus();
        require(!initial.requested && initial.available == (added != 0) &&
                !initial.gpuStages && initial.cpuStages == 1 && !initial.latencySamples &&
                rig.latency_samples() == conversion,
                "A new A1 should run on CPU and offer GPU only at supported host rates");
        rig.setGpuRequested(true);
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
        require(rig.gpuStatus().pendingGpuSwitch && !rig.gpuStatus().gpuStages,
                "Host-rate A1 opt-in did not defer the playing CPU stage");
        single.release();
        single.prepare(rate, 128, 2, 2);
#endif
        const auto status = rig.gpuStatus();
        require(status.requested && status.latencySamples == added &&
                status.gpuStages == (added ? 1u : 0u) && status.cpuStages == (added ? 0u : 1u) &&
                rig.latency_samples() == conversion + added,
                "A single A1 did not report the expected backend and PDC after opt-in");
        {
          using namespace pulp::gpu_audio;
          ScopedGpuAudioForce force(GpuAudioForce::Unavailable);
          require(force.engaged(), "Could not force GPU refusal at host rate");
          single.prepare(rate, 128, 2, 2);
        }
        const auto refused = rig.gpuStatus();
        require(refused.requested && !refused.available && !refused.gpuStages &&
                refused.cpuStages == 1 && !refused.latencySamples &&
                rig.latency_samples() == conversion,
                "Refused GPU changed the saved preference or retained GPU latency");
      }
      const auto state = [&] {
        pulp::format::HeadlessHost source(createTone3000);
        auto& sourceProcessor = static_cast<t3k::Processor&>(*source.processor());
        sourceProcessor.loadModel(argv[2]);
        sourceProcessor.loadModel(argv[2], true);
        sourceProcessor.loadModel(argv[2], true);
        require(!sourceProcessor.gpuStatus().requested, "Loading a rig opted in to GPU audio");
        sourceProcessor.setGpuRequested(true);
        source.prepare(48000, 128, 2, 2);
        return source.save_state();
      }();
      pulp::format::HeadlessHost restored(createTone3000);
      auto& processor = static_cast<t3k::Processor&>(*restored.processor());
      require(restored.load_state(state), "Could not restore GPU-requested state");

      for (const auto [rate, maxFrames, gpuLatency] : {
               std::array{48000, 128, 1152}, std::array{44100, 127, 1058},
               std::array{88200, 128, 0}, std::array{96000, 511, 2304},
               std::array{48000, 64, 1152}}) {
        pulp::format::HeadlessHost empty(createTone3000);
        empty.prepare(rate, maxFrames, 2, 2);
        restored.prepare(rate, maxFrames, 2, 2);
        const auto status = processor.gpuStatus();
        if (gpuLatency != 0 && status.gpuStages != 3)
          throw std::runtime_error(std::to_string(rate) + " Hz: " + std::string(status.problem));
        require(status.requested && status.latencySamples == gpuLatency &&
                status.gpuStages == (gpuLatency == 0 ? 0u : 3u),
                "Unexpected GPU request, prepared backend count or host latency");
        require(processor.latency_samples() == empty.processor()->latency_samples() + gpuLatency,
                "Processor PDC disagrees with aggregate GPU delay");
        std::cout << rate << " Hz: GPU request retained, " << status.gpuStages
                  << " prepared GPU stages, PDC " << processor.latency_samples() << '\n';
      }
      return 0;
    } catch (const std::exception& error) {
      std::cerr << error.what() << '\n';
      return 1;
    }
  }

  if (argc == 4 && std::string_view(argv[1]) == "--replay-catalog-download") {
    try {
      std::vector<uint8_t> downloadedNamState;
      std::vector<uint8_t> localNamState;
      for (const bool nam : {true, false}) {
        const auto* file = argv[nam ? 2 : 3];
        const std::string format = nam ? "nam" : "ir";
        std::ifstream input(file, std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(input)), {});
        require(!bytes.empty(), "Replay asset is empty");
        constexpr auto modelResponse = R"json({"data":[
          {"id":41,"name":"First model","model_url":"https://www.tone3000.com/api/v1/models/first"},
          {"id":42,"name":"Second model","model_url":"https://files.tone3000.com/models/second"}
        ],"total_pages":1})json";
        constexpr std::string_view token = "fixture-token";
        int requests = 0;
        bool cancelled = false;
        auto replay = [&](bool cancelAfterResponse, int assetStatus) {
          requests = 0;
          cancelled = false;
          return t3k::downloadFirstCatalogModel(t3k::parseCatalogModels(modelResponse, format),
              [&](const std::string& path) {
                return t3k::downloadCatalogAsset(path, token,
                    [&](const std::string& endpoint, std::string_view authorization) -> pulp::runtime::HttpResponse {
                      ++requests;
                      if (requests == 1) {
                        require(endpoint == "https://www.tone3000.com/api/v1/models/first" && authorization == token,
                                "Expected the first compatible model on the authenticated file host");
                        return {.status_code = 302, .headers = {{"location", "https://files.tone3000.com/download"}}};
                      }
                      require(requests == 2 && endpoint == "https://files.tone3000.com/download" && authorization.empty(),
                              "The file host must receive no bearer token");
                      cancelled = cancelAfterResponse;
                      return {.status_code = assetStatus, .body = assetStatus == 200 ? bytes : std::string{}};
                    }, [&] { return cancelled; });
              });
        };

        auto downloaded = replay(false, 200);
        require(downloaded.asset.error.empty() && downloaded.model.id == 41 &&
                    downloaded.hasOtherModels && requests == 2,
                "Could not resolve and download the replay model");
        require(downloaded.asset.bytes == std::vector<uint8_t>(bytes.begin(), bytes.end()),
                "The downloaded bytes differ from the fixture");

        pulp::format::HeadlessHost catalog(createTone3000), local(createTone3000);
        auto& catalogProcessor = static_cast<t3k::Processor&>(*catalog.processor());
        auto& localProcessor = static_cast<t3k::Processor&>(*local.processor());
        if (nam) {
          // Unpaced equality checks need deterministic CPU renders. The paced
          // GPU tests measure actual delivery and fallback separately.
          catalogProcessor.setGpuRequested(false);
          localProcessor.setGpuRequested(false);
        } else {
          require(catalog.load_state(downloadedNamState), "Could not seed the previously downloaded NAM");
          require(local.load_state(localNamState), "Could not seed the matching local NAM");
        }
        catalogProcessor.loadCatalogAsset(std::move(downloaded.asset.bytes), nam, true, {},
                                          {"Replay tone", downloaded.model.title, {}, 7, downloaded.model.id, 1, true});
        if (nam) localProcessor.loadModel(file);
        else localProcessor.loadCabinet(file, true);
        require(catalogProcessor.blockCount() == (nam ? 1 : 2) && catalogProcessor.blockIsModel(0) &&
                    (nam || !catalogProcessor.blockIsModel(1)),
                "Catalog replay produced the wrong chain order");
        catalog.prepare(48000, 128, 2, 2);
        local.prepare(48000, 128, 2, 2);
        require(!catalogProcessor.gpuStatus().requested && !localProcessor.gpuStatus().requested,
                "Unpaced catalog replay requires the CPU on both rigs");
        const auto expected = render(local);
        require(render(catalog) == expected, "The downloaded model did not render like the local file");

        auto restoredState = catalog.save_state();
        if (nam) {
          downloadedNamState = restoredState;
          localNamState = local.save_state();
        }
        pulp::format::HeadlessHost restored(createTone3000);
        require(restored.load_state(restoredState), "Could not restore the downloaded rig");
        restored.prepare(48000, 128, 2, 2);
        pulp::format::HeadlessHost restoredLocal(createTone3000);
        require(restoredLocal.load_state(local.save_state()), "Could not restore the local rig");
        restoredLocal.prepare(48000, 128, 2, 2);
        const auto& restoredProcessor = static_cast<t3k::Processor&>(*restored.processor());
        const auto& restoredLocalProcessor = static_cast<t3k::Processor&>(*restoredLocal.processor());
        require(!restoredProcessor.gpuStatus().requested && !restoredLocalProcessor.gpuStatus().requested,
                "Restoring the catalog replay lost the CPU preference");
        const auto tailFrames = restored.processor()->descriptor().tail_samples;
        require(render(restored, tailFrames) == render(restoredLocal, tailFrames),
                "The restored download did not match the restored local render");
        const auto names = restoredProcessor.blockNames(nam ? 0 : 1);
        require(names.toneId == 7 && names.modelId == 41, "Catalog provenance was lost on restore");

        const auto denied = replay(false, 403);
        require(denied.asset.bytes.empty() && denied.asset.error.find("403") != std::string::npos,
                "A denied download must report the server status without returning an asset");
        const auto stopped = replay(true, 200);
        require(stopped.asset.bytes.empty() && !stopped.asset.error.empty() && requests == 2,
                "An in-flight cancellation must discard even a successful response");
        std::cout << format << (nam ? ": downloaded NAM" : ": appended IR after downloaded NAM")
                  << ", rendered and restored; denial and cancellation passed.\n";
      }
      return 0;
    } catch (const std::exception& error) {
      std::cerr << error.what() << '\n';
      return 1;
    }
  }
  if (argc == 4 && std::string_view(argv[1]) == "--verify-a2-default") {
    try {
      static const std::string path = argv[3];
      require(!std::filesystem::exists(path), "Use a new settings fixture path");
      auto factory = []() -> std::unique_ptr<pulp::format::Processor> {
        return std::make_unique<t3k::Processor>(path);
      };
      pulp::format::HeadlessHost host(factory);
      auto& processor = static_cast<t3k::Processor&>(*host.processor());
      processor.loadModel(argv[2], true);
      std::ifstream source(argv[2], std::ios::binary);
      const std::vector<uint8_t> data(std::istreambuf_iterator<char>{source}, {});
      const auto matchesTier = [&](const t3k::Processor& rig, std::size_t index, bool full) {
        const auto settings = rig.blockSettings(index);
        const auto options = rig.blockTierOptions(index);
        if (!settings || !options || !options->a2 || options->high() != full) return false;
        const auto selected = t3k::importA2Model(data, settings->modelSize);
        return selected && (selected->kind == t3k::A2Model::Kind::Full) == full;
      };
      require(matchesTier(processor, 0, false), "Expected an A2-Lite block from the default settings");

      require(processor.blockSettings(0)->normalizeModel, "New NAM blocks should normalize by default");
      const auto renderWith = [&](bool normalized, bool forceSerial) {
        pulp::format::HeadlessHost fixture(factory);
        auto& model = static_cast<t3k::Processor&>(*fixture.processor());
        model.loadModel(argv[2]);
        auto settings = *model.blockSettings(0);
        settings.normalizeModel = normalized;
        if (forceSerial) settings.mix = 1.0f;
        require(model.setBlockSettings(0, settings), "Could not set the normalization fixture");
        fixture.prepare(48000, 128, 2, 2);
        return render(fixture);
      };
      const auto normalized = renderWith(true, false);
      const auto serial = renderWith(true, true);
      const auto raw = renderWith(false, false);
      require(normalized.size() == serial.size() &&
                  std::equal(normalized.begin(), normalized.end(), serial.begin(),
                             [](float a, float b) { return std::abs(a - b) < 1e-6f; }),
              "Compact and serial normalization must render the same signal");
      require(raw != normalized, "The normalization fixture must exercise model loudness metadata");
      auto first = *processor.blockSettings(0);
      first.normalizeModel = false;
      require(processor.setBlockSettings(0, first), "Could not turn off block normalization");
      pulp::state::PropertiesFile preferences;
      preferences.set_bool(t3k::fullNamTierPreference, true);
      require(preferences.save(path), "Could not save the A2-Full preference");
      processor.loadModel(argv[2], true);
      require(matchesTier(processor, 0, false) && matchesTier(processor, 1, true),
              "A2-Full must apply to new blocks while preserving existing blocks");
      const auto liteSize = processor.blockSettings(0)->modelSize;
      const auto fullSize = processor.blockSettings(1)->modelSize;
      const auto restoredBoth = [&](const t3k::Processor& rig) {
        return matchesTier(rig, 0, false) && matchesTier(rig, 1, true) &&
               rig.blockSettings(0)->modelSize == liteSize && rig.blockSettings(1)->modelSize == fullSize;
      };
      const auto saved = host.save_state();
      const auto presetPath = path + ".tonepreset";
      require(!std::filesystem::exists(presetPath), "Use a new preset fixture path");
      processor.savePreset(presetPath);

      preferences.set_bool(t3k::fullNamTierPreference, false);
      require(preferences.save(path), "Could not save the A2-Lite preference");
      pulp::format::HeadlessHost restored(factory);
      require(restored.load_state(saved), "Could not restore both A2 tiers");
      auto& reopened = static_cast<t3k::Processor&>(*restored.processor());
      require(restoredBoth(reopened) &&
                  !reopened.blockSettings(0)->normalizeModel && reopened.blockSettings(1)->normalizeModel,
              "Restoring a rig must keep saved tiers and normalization");
      reopened.loadModel(argv[2], true);
      require(matchesTier(reopened, 2, false), "New blocks must use the current A2-Lite default");
      reopened.loadPreset(presetPath);
      require(reopened.blockCount() == 2 && restoredBoth(reopened),
              "Loading a preset must preserve both saved A2 tiers");
      std::cout << "A2 defaults and normalization preserve existing blocks, host state, and saved presets.\n"
                << "Compact and serial normalization match and differ from disabled normalization.\n";
      return 0;
    } catch (const std::exception& error) {
      std::cerr << error.what() << '\n';
      return 1;
    }
  }
  const bool verifyAppend = argc == 4 && std::string_view(argv[1]) == "--verify-preset-append";
  const bool verifyHosted = argc > 3 && !verifyAppend;
  if ((argc >= 3 && std::string_view(argv[1]) == "--verify-preset") || verifyAppend) {
    try {
      pulp::format::HeadlessHost host(createTone3000);
      auto& processor = static_cast<t3k::Processor&>(*host.processor());
      const auto values = processor.loadPreset(argv[2]);
      for (std::size_t i = 0; i < values.size(); ++i)
        host.state().set_value(t3k::controls[i].id, values[i]);
      if (verifyAppend) {
        const auto count = processor.blockCount();
        const auto before = processor.serialize_plugin_state();
        const auto expectedLane = processor.chainRouting().merged ? t3k::ChainLane::tail : t3k::ChainLane::left;
        processor.loadCabinet(argv[3], true);
        require(processor.blockCount() == count + 1 && processor.blockLane(count) == expectedLane,
                "The appended cabinet landed in the wrong lane");
        const auto after = processor.serialize_plugin_state();
        require(processor.undoChain() && processor.serialize_plugin_state() == before,
                "Undo did not remove the appended cabinet");
        require(processor.redoChain() && processor.serialize_plugin_state() == after,
                "Redo did not restore the appended cabinet");
      }
      const auto seed = host.save_state();
      host.prepare(48000, 128, 2, 2);
      const auto tailFrames = verifyHosted ? host.processor()->descriptor().tail_samples : 0;
      const auto samples = render(host, tailFrames);
      require(std::all_of(samples.begin(), samples.end(), [](float value) {
        return std::isfinite(value);
      }), "Preset rendered nonfinite samples");
      if (processor.hasBranchedRouting() && processor.blockCount() > 1) {
        const auto original = processor.serialize_plugin_state();
        const auto initialPan = processor.lanePan();
        const t3k::LanePan editedPan{{.2f, .7f}, false};
        require(processor.setLanePan(editedPan) && processor.lanePan() == editedPan,
                "Could not edit lane pan");
        const auto panned = processor.serialize_plugin_state();
        require(processor.undoChain() && processor.lanePan() == initialPan &&
                    processor.serialize_plugin_state() == original,
                "Undo did not restore the original pan");
        pulp::format::HeadlessHost panHost(createTone3000);
        auto& panProcessor = static_cast<t3k::Processor&>(*panHost.processor());
        require(panProcessor.deserialize_plugin_state(panned) && panProcessor.lanePan() == editedPan,
                "State restore lost the lane pan");
        const t3k::LanePan movedLeft{{.25f, .7f}, false}, movedRight{{.25f, .75f}, false};
        require(panProcessor.setLanePan(movedLeft) && panProcessor.setLanePan(movedRight) &&
                    panProcessor.undoChain() && panProcessor.lanePan() == movedLeft &&
                    panProcessor.undoChain() && panProcessor.lanePan() == editedPan,
                "Independent pan edits did not get separate undo steps");
        std::vector<t3k::ChainLane> originalLanes;
        for (std::size_t i = 0; i < panProcessor.blockCount(); ++i)
          originalLanes.push_back(panProcessor.blockLane(i));
        require(panProcessor.setLanePolarity(0, true) || panProcessor.lanePolarity()[0],
                "Could not set left lane polarity");
        require(panProcessor.setLanePolarity(1, false) || !panProcessor.lanePolarity()[1],
                "Could not clear right lane polarity");
        const auto beforeSwap = panProcessor.serialize_plugin_state();
        require(panProcessor.swapStereoLanes() && panProcessor.lanePan() == editedPan &&
                    panProcessor.lanePolarity() == std::array{false, true},
                "Swap did not exchange polarity while retaining pan");
        for (std::size_t i = 0; i < originalLanes.size(); ++i) {
          using Lane = t3k::ChainLane;
          const auto lane = originalLanes[i];
          const auto expected = lane == Lane::left ? Lane::right : lane == Lane::right ? Lane::left : lane;
          require(panProcessor.blockLane(i) == expected, "Swap changed the wrong lane");
        }
        require(panProcessor.undoChain() && panProcessor.serialize_plugin_state() == beforeSwap,
                "Undo did not restore the original lanes");
        if (processor.chainRouting().merged) {
          const auto count = processor.blockCount();
          pulp::format::HeadlessHost unedited(createTone3000);
          require(unedited.load_state(seed), "Could not load Align reference");
          unedited.prepare(48000, 128, 2, 2);
          require(render(unedited, tailFrames) == samples, "Align reference differed before the edit");
          require(processor.setMergeAlignment({true, .75f}), "Could not adjust Align in the running rig");
          const auto adjusted = render(host);
          require(adjusted != render(unedited) && std::ranges::all_of(adjusted,
                      [](float value) { return std::isfinite(value); }),
                  "Align edit did not change the running signal");
          require(processor.undoChain() && processor.serialize_plugin_state() == original,
                  "Undo did not restore the original Align setting");
          require(processor.removeMerge() && !processor.chainRouting().merged &&
                      processor.chainRouting().branched && processor.blockCount() == count,
                  "Removing the merge changed the block count or removed the branch");
          for (std::size_t i = 0; i < count; ++i)
            require(processor.blockLane(i) != t3k::ChainLane::tail, "A block remained on the removed tail");
          require(processor.undoChain() && processor.serialize_plugin_state() == original,
                  "Undo did not restore the shared tail");
        } else {
          if (processor.lanePan().position == t3k::LanePan{}.position) {
            pulp::format::HeadlessHost invertedHost(createTone3000);
            require(invertedHost.load_state(seed), "Could not load polarity reference");
            auto& inverted = static_cast<t3k::Processor&>(*invertedHost.processor());
            const bool invertLeft = !inverted.lanePolarity()[0];
            require(inverted.setLanePolarity(0, invertLeft), "Could not switch lane polarity");
            const auto flipped = inverted.serialize_plugin_state();
            require(inverted.undoChain() && inverted.serialize_plugin_state() == original &&
                        inverted.redoChain() && inverted.serialize_plugin_state() == flipped,
                    "Undo or redo did not preserve lane polarity");
            require(inverted.deserialize_plugin_state(flipped) && inverted.lanePolarity()[0] == invertLeft,
                    "Restoring the rig did not preserve lane polarity");
            invertedHost.prepare(48000, 128, 2, 2);
            const auto changed = render(invertedHost, tailFrames);
            for (std::size_t i = 0; i < samples.size(); ++i) {
              const auto expected = (i / renderBlockFrames) % 2 == 0 ? -samples[i] : samples[i];
              require(std::abs(changed[i] - expected) < 1e-5f, "The polarity switch changed the wrong channel");
            }

            pulp::format::HeadlessHost soloHost(createTone3000);
            require(soloHost.load_state(seed), "Could not load Solo reference");
            auto& solo = static_cast<t3k::Processor&>(*soloHost.processor());
            solo.setLaneSolo(1, true);
            require(solo.serialize_plugin_state() == original, "Solo changed the saved rig");
            soloHost.prepare(48000, 128, 2, 2);
            const auto monitored = render(soloHost);
            const auto inputSamples = renderInputBlocks * renderBlockFrames * 2;
            float mutedPeak = 0;
            for (std::size_t i = 0; i < inputSamples; ++i) {
              if ((i / renderBlockFrames) % 2 == 1)
                require(monitored[i] == samples[i], "Solo changed the audible lane");
              else if (i >= inputSamples * 3 / 4)
                mutedPeak = std::max(mutedPeak, std::abs(monitored[i]));
            }
            require(mutedPeak < .01f, "Solo did not attenuate the other lane");
            solo.loadPreset(argv[2]);
            require(solo.laneSolo() == std::array{false, false}, "Preset load retained the previous Solo");

          }

          const auto count = processor.blockCount();
          for (std::size_t anchor = 0; anchor < count; ++anchor) {
            const auto lane = processor.blockLane(anchor);
            if (lane != t3k::ChainLane::left && lane != t3k::ChainLane::right) continue;
            std::vector<t3k::ChainLane> expected;
            for (std::size_t i = 0; i < count; ++i) {
              const auto before = processor.blockLane(i);
              expected.push_back(i > anchor && before == lane ? t3k::ChainLane::tail : before);
            }
            require(processor.createMerge(anchor) && processor.chainRouting().merged,
                    "Could not create a merge on the selected lane");
            for (std::size_t i = 0; i < count; ++i)
              require(processor.blockLane(i) == expected[i], "Merge moved a block to the wrong lane");
            require(processor.undoChain() && processor.serialize_plugin_state() == original,
                    "Undo did not remove the new merge");
            break;
          }
        }
        require(processor.moveBlock(0, processor.blockCount() - 1),
                "Could not move a routed block");
        const auto moved = processor.serialize_plugin_state();
        require(moved != original, "Routed move did not change the rig");
        require(processor.undoChain() && processor.serialize_plugin_state() == original,
                "Undo did not restore the routed rig");
        require(processor.redoChain() && processor.serialize_plugin_state() == moved,
                "Redo did not restore the moved rig");
        pulp::format::HeadlessHost restored(createTone3000);
        auto& restoredProcessor = static_cast<t3k::Processor&>(*restored.processor());
        require(restoredProcessor.deserialize_plugin_state(moved) &&
                    restoredProcessor.serialize_plugin_state() == moved,
                "Save and restore did not preserve the routed move");
        restored.prepare(48000, 128, 2, 2);
        const auto movedSamples = render(restored, tailFrames);
        require(movedSamples != samples && std::all_of(movedSamples.begin(), movedSamples.end(),
                    [](float value) { return std::isfinite(value); }),
                "The routed move did not produce valid changed audio");
      }
      if (verifyHosted) {
#if defined(T3K_CHECK_PLUGIN_FORMATS) && defined(T3K_CHECK_AUV2)
        require(argc == 6, "Pass the CLAP executable, VST3 bundle and AU executable");
        pulp::format::HeadlessHost reference(createTone3000);
        require(reference.load_state(seed), "Could not reload the factory preset");
        const auto processorState = reference.processor()->serialize_plugin_state();
        reference.prepare(48000, 128, 2, 2);
        const auto expected = render(reference, tailFrames);
        require(expected == samples, "Direct preset restore rendered different samples");
        checkClapState(argv[3], seed, processorState, expected, tailFrames);
        checkVst3State(argv[4], seed, expected, tailFrames);
        checkAuState(argv[5], seed, expected, tailFrames);
#else
        throw std::runtime_error("Hosted preset comparison requires the macOS format checker");
#endif
      }
      std::cout << "Loaded " << processor.blockCount() << " blocks and rendered "
                << samples.size() / 2 << " stereo frames\n";
      return 0;
    } catch (const std::exception& error) {
      std::cerr << error.what() << '\n';
      return 1;
    }
  }
  const bool irTailOnly = argc == 2 && std::string_view(argv[1]) == "--check-ir-tail";
  if (!irTailOnly && argc != 3
#if defined(T3K_CHECK_PLUGIN_FORMATS)
      && argc != 4 && argc != 5
#if defined(T3K_CHECK_AUV2)
      && argc != 6
#endif
#endif
  ) {
    std::cerr << "Usage: " << argv[0] << " <file.nam> <cabinet.wav>"
#if defined(T3K_CHECK_PLUGIN_FORMATS)
              << " [CLAP bundle executable [VST3 bundle"
#if defined(T3K_CHECK_AUV2)
              << " [AU bundle executable]"
#endif
              << "]]"
#endif
              << "\n       " << argv[0] << " --verify-preset <file.tonepreset>"
              << "\n       " << argv[0] << " --check-branch-input"
              << "\n       " << argv[0] << " --check-ir-tail\n";
    return 2;
  }
  try {
    ir_test::checkSparseIrTails();
    ir_test::checkLongIrCancellation();
    ir_test::checkIrReloadBeforePrepare();
    ir_test::checkIrReprepareAtPartitionBoundary();
    ir_test::checkResampledIrTail();
    ir_test::checkDenseIrMix();
    std::cout << "Stereo IR tail, 96 kHz resampling and mix checks passed at -100 dBFS.\n";
    if (irTailOnly) return 0;
    checkCatalogGrant();
    std::cout << "Catalog device login dropped prior state and same-session refresh handled rotation.\n";
    checkA2GpuPreference();
    {
      pulp::format::HeadlessHost eqHost(createTone3000);
      auto& eqProcessor = static_cast<t3k::Processor&>(*eqHost.processor());
      // This is a zero-latency CPU spectrum and EQ reference. The opt-in
      // GPU path is tested with paced blocks in checkGpuOptOut.
      eqProcessor.setGpuRequested(false);
      eqProcessor.loadModel(argv[1]);
      auto settings = *eqProcessor.blockSettings(0);
      settings.mix = 1.0f;
      require(eqProcessor.setBlockSettings(0, settings), "Could not set the EQ test mix");
      const auto flatState = eqHost.save_state();
      const auto renderState = [](const auto& state) {
        pulp::format::HeadlessHost host(createTone3000);
        require(host.load_state(state), "Could not load EQ test state");
        host.prepare(48000, 128, 2, 2);
        return render(host);
      };
      const auto flat = renderState(flatState);
      {
        pulp::format::HeadlessHost spectrumHost(createTone3000);
        require(spectrumHost.load_state(flatState), "Could not restore the spectrum fixture");
        auto& spectrumProcessor = static_cast<t3k::Processor&>(*spectrumHost.processor());
        auto& spectrum = spectrumProcessor.blockSpectrum();
        spectrumHost.prepare(48000, 128, 2, 2);
        require(spectrum.open(0) && !spectrum.open(1), "Spectrum allowed two simultaneous readers");
        require(render(spectrumHost) == flat, "Spectrum tap changed audio");
        const auto bins = spectrum.read(1.0 / 30);
        require(*std::max_element(bins.begin(), bins.end()) > -60, "Spectrum did not receive block audio");
        render(spectrumHost);
        spectrum.close();
        require(spectrum.open(1), "Could not switch the spectrum to a different block");
        const auto resetBins = spectrum.read(1.0 / 30);
        require(*std::max_element(resetBins.begin(), resetBins.end()) <= -99,
                "Spectrum retained queued audio from the previous block");
        spectrum.close();
        std::cout << "Block spectrum captured audio, preserved samples, and rejected stale packets.\n";
      }
      settings.eq.bands[2].gainDb = 12.0f;
      {
        t3k::BlockEq::History live;
        live.retune(t3k::BlockEq(settings.eq, 48000));
        for (int sample = 0; sample < 24; ++sample) {
          live.process(.5f, 0);
          live.process(-.25f, 1);
        }
        auto edited = settings.eq;
        edited.bands[1].gainDb = 3.0f;
        edited.bands[2].gainDb = 11.9f;
        const t3k::BlockEq updated(edited, 48000);
        live.retune(updated);
        t3k::BlockEq::History reset;
        reset.retune(updated);
        const auto leftTail = live.process(0, 0);
        const auto rightTail = live.process(0, 1);
        require(std::abs(leftTail) > .001f && std::abs(rightTail + leftTail * .5f) < 1e-6f &&
                    reset.process(0, 0) == 0 && reset.process(0, 1) == 0,
                "A live EQ edit discarded or exchanged the two channels' filter history");
      }
      require(eqProcessor.setBlockSettings(0, settings), "Could not set the EQ band");
      const auto postState = eqHost.save_state();
      const auto post = renderState(postState);
      require(post != flat && std::all_of(post.begin(), post.end(), [](float x) { return std::isfinite(x); }),
              "Post EQ did not shape the wet signal");
      pulp::format::HeadlessHost reopen(createTone3000);
      require(reopen.load_state(postState) && reopen.save_state() == postState,
              "EQ settings did not round-trip");
      settings.eq.pre = true;
      require(eqProcessor.setBlockSettings(0, settings), "Could not enable pre EQ");
      const auto pre = renderState(eqHost.save_state());
      require(pre != post, "Pre EQ did not change the order of processing");
      settings.eq.enabled = false;
      require(eqProcessor.setBlockSettings(0, settings) && renderState(eqHost.save_state()) == flat,
              "Bypassed EQ changed audio");
      settings.mix = 0.0f;
      require(eqProcessor.setBlockSettings(0, settings), "Could not set the EQ test dry mix");
      const auto dry = renderState(eqHost.save_state());
      settings.eq.enabled = true;
      require(eqProcessor.setBlockSettings(0, settings) && renderState(eqHost.save_state()) == dry,
              "Block EQ changed the fully dry signal");
      const auto verifyBlend = [](const auto& mixed, const auto& dry, const auto& wet) {
        require(mixed.size() == dry.size() && mixed.size() == wet.size(), "EQ render lengths differ");
        float referencePeak = 1.0f;
        for (std::size_t i = 0; i < mixed.size(); ++i)
          referencePeak = std::max({referencePeak, std::abs(dry[i]), std::abs(wet[i])});
        // Resampler rounding depends on the signal entering its filter history.
        const float tolerance = 2e-6f * referencePeak;
        for (std::size_t i = 0; i < mixed.size(); ++i) {
          const float reference = 0.75f * dry[i] + 0.25f * wet[i];
          const float error = std::abs(mixed[i] - reference);
          if (!(error < tolerance)) {
            std::cerr << "Mix mismatch at sample " << i << ": got " << mixed[i]
                      << ", expected " << reference << ", error " << error << '\n';
            require(false, "Partial mix did not preserve the dry tap before PRE EQ");
          }
        }
      };
      settings.mix = 0.25f;
      require(eqProcessor.setBlockSettings(0, settings), "Could not set partial NAM mix");
      verifyBlend(renderState(eqHost.save_state()), dry, pre);

      pulp::format::HeadlessHost irHost(createTone3000);
      auto& irProcessor = static_cast<t3k::Processor&>(*irHost.processor());
      irProcessor.loadCabinet(argv[2]);
      auto irSettings = *irProcessor.blockSettings(0);
      irSettings.eq = settings.eq;
      irSettings.mix = 1.0f;
      require(irProcessor.setBlockSettings(0, irSettings), "Could not set the wet IR reference");
      const auto wetIr = renderState(irHost.save_state());
      irSettings.mix = 0.0f;
      require(irProcessor.setBlockSettings(0, irSettings), "Could not set the dry IR reference");
      const auto dryIr = renderState(irHost.save_state());
      irSettings.mix = 0.25f;
      require(irProcessor.setBlockSettings(0, irSettings), "Could not set partial IR mix");
      verifyBlend(renderState(irHost.save_state()), dryIr, wetIr);

      settings.eq.bands[2].q = 0.0f;
      require(!eqProcessor.setBlockSettings(0, settings), "Accepted an invalid EQ band");
      std::cout << "Block EQ passed pre/post processing, partial NAM and IR mix, bypass and state restore.\n";
    }
    if (argc >= 4) {
      // Hosted CI supplies a stateful NAM. Leave the model/cabinet-only
      // checks independent of that fixture's history. The legacy round trip
      // opts in on a prepared rig, so block GPU acquisition just for it.
      using namespace pulp::gpu_audio;
      ScopedGpuAudioForce unavailable(GpuAudioForce::Unavailable);
      require(forced_unavailable_reason() != GpuAudioUnavailableReason::None,
              "GPU acquisition was not disabled for preference checks");
      checkGpuPreferenceState(argv[1]);
    }
    pulp::format::HeadlessHost reference(createTone3000);
    auto& processor = static_cast<t3k::Processor&>(*reference.processor());
    // Exercise the production default in the hosted acceptance tests.
    require(!processor.gpuStatus().requested, "Fresh host requested GPU audio");
    processor.loadModel(argv[1]);
    require(!processor.gpuStatus().requested, "Loading a model opted in to GPU audio");
    if (const char* followingModel = std::getenv("T3K_TEST_APPEND_NAM"))
      processor.loadModel(followingModel, true);
    processor.loadCabinet(argv[2]);
    if (std::getenv("T3K_TEST_EDIT_BLOCKS")) {
      require(processor.setBlockSettings(0, {0.625f, 0.375f, 0.75f, 1.0f, true}),
              "Could not set model trims, mix, tier, and normalization");
      require(processor.setBlockSettings(processor.blockCount() - 1, {0.5625f, 0.4375f, 0.4f}),
              "Could not set IR trims and mix");
    }
    if (std::getenv("T3K_TEST_BLOCK_EQ")) {
      auto modelSettings = *processor.blockSettings(0);
      modelSettings.eq.pre = true;
      modelSettings.eq.bands[2].gainDb = 6;
      require(processor.setBlockSettings(0, modelSettings), "Could not set hosted NAM EQ");
      const auto cabinetIndex = processor.blockCount() - 1;
      auto cabinetSettings = *processor.blockSettings(cabinetIndex);
      cabinetSettings.eq.bands.back().type = t3k::BlockEqType::highCut;
      cabinetSettings.eq.bands.back().frequency = 3800;
      require(processor.setBlockSettings(cabinetIndex, cabinetSettings), "Could not set hosted IR EQ");
      std::cout << "Using active pre-NAM and post-IR EQ for the host round-trip.\n";
    }
    reference.state().set_value(t3k::inputLevelId, 0.375f);
    reference.state().set_value(t3k::outputLevelId, 0.625f);
    reference.state().set_value(t3k::gateThresholdId, 0.85f);
    reference.state().set_value(t3k::gateReleaseId, 0.4f);
    reference.state().set_value(t3k::gateHoldId, 0.2f);
    reference.state().set_value(t3k::gateRangeId, 0.5f);
    reference.prepare(48000, 128, 2, 2);
    if (std::getenv("T3K_TEST_EDIT_BLOCKS")) processor.loadModel(argv[1]);
    const bool reorder = std::getenv("T3K_TEST_REORDER_BLOCKS") != nullptr;
    std::vector<float> original;
    if (reorder) {
      const auto originalState = reference.save_state();
      const auto last = processor.blockCount() - 1;
      const auto model = processor.blockSettings(0);
      const auto impulse = processor.blockSettings(last);
      require(!processor.moveBlock(0, last + 1) && !processor.moveBlock(0, 0),
              "An invalid move changed the rig");
      require(reference.save_state() == originalState, "An invalid move changed serialized state");
      require(processor.moveBlock(0, last), "Could not move the first model after the IR");
      require(processor.blockIsModel(last) && processor.blockSettings(last) == model &&
              !processor.blockIsModel(last - 1) && processor.blockSettings(last - 1) == impulse,
              "Moving a block detached its assets or settings");
      require(processor.moveBlock(last, 0) && reference.save_state() == originalState,
              "Moving a block back did not restore the original state");
      require(processor.moveBlock(0, last), "Could not restore the test order");
      pulp::format::HeadlessHost baseline(createTone3000);
      require(baseline.load_state(originalState), "Could not restore the original order");
      baseline.prepare(48000, 128, 2, 2);
      original = render(baseline);
    }
    {
      pulp::format::HeadlessHost tunerHost(createTone3000);
      auto& tunerProcessor = static_cast<t3k::Processor&>(*tunerHost.processor());
      tunerHost.prepare(48000, 128, 2, 2);
      auto& tuner = tunerProcessor.tuner();
      require(tuner.open(), "Could not open tuner");
      require(!tuner.open(), "A second reader acquired the same tuner input");
      pulp::audio::Buffer<float> tone(2, 128), out(2, 128);
      const auto in = std::as_const(tone).view();
      auto output = out.view();
      const t3k::TunerInput::Reading expectedPitches[] = {
          {110.0, 0, 9}, {193.4133, -23, 7}, {335.0046, 28, 4}, {371.9184, 9, 6},
      };
      for (const auto& expectedPitch : expectedPitches) {
        t3k::TunerInput::Reading reading;
        for (int block = 0; block < 60; ++block) {
          for (int i = 0; i < 128; ++i) {
            const auto sample = static_cast<float>(
                .2 * std::sin(2 * std::numbers::pi * expectedPitch.frequency * (block * 128 + i) / 48000));
            tone.channel(0)[i] = sample;
            tone.channel(1)[i] = sample;
          }
          tunerHost.process(output, in);
          reading = tuner.read();
        }
        require(reading.note == expectedPitch.note &&
                    std::abs(reading.frequency - expectedPitch.frequency) < .5 &&
                    std::abs(reading.cents - expectedPitch.cents) < 4,
                "Tuner did not resolve the expected note and cents");
      }
      tuner.setMuted(true);
      for (int block = 0; block < 12; ++block) tunerHost.process(output, in);
      require(std::all_of(out.channel(0).begin(), out.channel(0).end(),
                          [](float sample) { return sample == 0; }),
              "Tuner mute did not silence the output");
      tuner.close();
      for (int block = 0; block < 12; ++block) tunerHost.process(output, in);
      require(std::any_of(out.channel(0).begin(), out.channel(0).end(),
                          [](float sample) { return std::abs(sample) > .01f; }),
              "Closing the tuner did not restore output");
      std::cout << "Tuner resolved in-tune, flat, sharp and accidental input, muted output, and restored it on close.\n";
    }
    checkChainHistory(argv[1], argv[2]);
    checkRestoreFade();
    checkRestoreFadeRateChanges();
    const auto state = reference.save_state();
    pulp::format::HeadlessHost restoredReference(createTone3000);
    require(restoredReference.load_state(state), "Could not restore the reference rig");
    restoredReference.prepare(48000, 128, 2, 2);
    const auto expected = render(restoredReference);
    if (reorder) {
      require(expected != original, "Reordering did not change the rendered signal");
      std::cout << "Moving a block preserved its settings and changed the audible signal order.\n";
    }
    {
      pulp::format::HeadlessHost observed(createTone3000);
      require(observed.load_state(state), "Could not restore rig for block meter test");
      auto& monitored = static_cast<t3k::Processor&>(*observed.processor());
      observed.prepare(48000, 128, 2, 2);
      monitored.setMetering(true);
      monitored.setBlockMetering(0, true);
      require(render(observed) == expected, "Metering changed rendered audio");
      const float callbackLoad = monitored.takeCallbackLoadPercent();
      require(std::isfinite(callbackLoad) && callbackLoad > 0, "Open meter did not measure callback load");
      const auto live = monitored.takeBlockMeterPeaks(0);
      const auto unsubscribed = monitored.takeBlockMeterPeaks(1);
      require(live.input > 0 && live.output > 0 && unsubscribed.input == 0 &&
              unsubscribed.output == 0, "Only the selected block should report live peaks");
      monitored.setBlockMetering(0, false);
      render(observed);
      const auto stopped = monitored.takeBlockMeterPeaks(0);
      require(stopped.input == 0 && stopped.output == 0, "Closed block meter kept publishing");
      monitored.setMetering(false);
      monitored.takeCallbackLoadPercent();
      render(observed);
      require(monitored.takeCallbackLoadPercent() == 0, "Closed meter kept measuring callback load");
      std::cout << "Selected block reported peaks without changing audio and stopped when closed.\n";
    }
    if (const char* presetDir = std::getenv("T3K_TEST_PRESET_DIR"))
      checkPreset(presetDir, processor, expected);

    pulp::format::HeadlessHost restored(createTone3000);
    require(restored.load_state(state), "Could not restore host state");
    require(std::abs(restored.state().get_value(t3k::inputLevelId) - 0.375f) < 1e-5f, "Input level was not restored");
    require(std::abs(restored.state().get_value(t3k::outputLevelId) - 0.625f) < 1e-5f, "Output level was not restored");
    restored.prepare(48000, 128, 2, 2);
    require(render(restored) == expected, "Restored rig rendered different samples");

    auto before = restored.processor()->serialize_plugin_state();
    require(before.size() > 12, "The saved processor state had no model bytes");
    auto truncated = before;
    truncated.pop_back();
    require(!restored.processor()->deserialize_plugin_state(truncated), "Truncated rig was accepted");
    require(restored.processor()->serialize_plugin_state() == before, "Invalid restore changed the active rig");
    std::cout << "Host state restored both parameters and rendered identical model/cabinet output. "
                 "Truncated processor state was rejected.\n";
    for (const auto rate : {44100, 96000}) {
      pulp::format::HeadlessHost loaded(createTone3000), empty(createTone3000);
      require(loaded.load_state(state), "Could not restore rig at alternate host rate");
      for (const auto& control : t3k::controls)
        empty.state().set_value(control.id, reference.state().get_value(control.id));
      loaded.prepare(rate, 128, 2, 2);
      empty.prepare(rate, 128, 2, 2);
      const int latency = loaded.processor()->latency_samples();
      require(latency > 0 && latency == empty.processor()->latency_samples(),
              "Conversion latency must be reported and independent of rig state");
      const auto audio = render(loaded);
      require(std::all_of(audio.begin(), audio.end(), [](float sample) { return std::isfinite(sample); }),
              "Resampled rig produced nonfinite output");
      require(audio != render(empty), "Resampled processor bypassed the loaded rig");
      std::cout << "Loaded rig rendered at " << rate << " Hz with " << latency << " samples of latency.\n";
    }
#if defined(T3K_CHECK_PLUGIN_FORMATS)
    if (argc >= 4) {
      pulp::format::HeadlessHost tailReference(createTone3000);
      require(tailReference.load_state(state), "Could not restore the reference rig for tail comparison");
      tailReference.prepare(48000, 128, 2, 2);
      const auto tailFrames = tailReference.processor()->descriptor().tail_samples;
      const auto withTail = render(tailReference, tailFrames);
      require(std::equal(expected.begin(), expected.end(), withTail.begin()),
              "Tail comparison changed the input interval");
      checkClapState(argv[3], state, before, withTail, tailFrames);
      if (argc >= 5) checkVst3State(argv[4], state, withTail, tailFrames);
#if defined(T3K_CHECK_AUV2)
      if (argc == 6) checkAuState(argv[5], state, withTail, tailFrames);
#endif
      std::cout << "Hosted comparison included " << withTail.size() / 2 - expected.size() / 2
                << " silent-input frames after the initial signal.\n";
    }
#endif
    {
      auto& edited = static_cast<t3k::Processor&>(*restored.processor());
      const auto count = edited.blockCount();
      require(!edited.removeBlock(count), "Out-of-range deletion succeeded");
      require(restored.save_state() == state, "Out-of-range deletion changed the rig");
      const auto nextType = edited.blockIsModel(1);
      const auto nextSettings = edited.blockSettings(1);
      require(edited.removeBlock(0) && edited.blockCount() == count - 1,
              "Could not delete the first selected block");
      require(edited.blockIsModel(0) == nextType && edited.blockSettings(0) == nextSettings,
              "Selected-block deletion changed the next block");
    }
    {
      pulp::format::HeadlessHost catalogHost(createTone3000);
      auto& catalog = static_cast<t3k::Processor&>(*catalogHost.processor());
      catalog.loadModel(argv[1]);
      const auto trims = t3k::BlockSettings{.input = .625f, .output = .375f, .mix = .75f};
      require(catalog.setBlockSettings(0, trims), "Could not set the existing block trims");
      const auto assetBytes = [](const char* path) {
        std::ifstream file(path, std::ios::binary);
        return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(file), {});
      };
      catalog.loadCatalogAsset(assetBytes(argv[2]), false, true);
      constexpr std::string_view artworkUrl = "https://assets.tone3000.com/images/example.png";
      catalog.loadCatalogAsset(assetBytes(argv[1]), true, true, {},
                               {"Example Amp", "Crunch", std::string(artworkUrl), 55, 108, 2, true, "amp", 12, 18});
      require(catalog.blockCount() == 3 && catalog.blockIsModel(0) &&
              !catalog.blockIsModel(1) && catalog.blockIsModel(2),
              "Catalog append did not preserve the existing model and chain order");
      require(catalog.blockSettings(0) == trims, "Catalog append changed existing block trims");
      const auto catalogState = catalogHost.save_state();
      pulp::format::HeadlessHost catalogRestore(createTone3000);
      require(catalogRestore.load_state(catalogState) && catalogRestore.save_state() == catalogState,
              "Catalog append did not round-trip the complete chain");
      auto& named = static_cast<t3k::Processor&>(*catalogRestore.processor());
      require(named.blockNames(0).tone == std::filesystem::path(argv[1]).stem().string() &&
              named.blockNames(2).tone == "Example Amp" && named.blockNames(2).model == "Crunch" &&
              named.blockNames(2).artwork == artworkUrl && named.blockNames(2).toneId == 55 &&
              named.blockNames(2).modelId == 108 && named.blockNames(2).modelPage == 2 &&
              named.blockNames(2).hasOtherModels && named.blockNames(2).gear == "amp" &&
              named.blockNames(2).modelPosition == 12 && named.blockNames(2).modelCount == 18,
              "Local and catalog metadata did not survive restore");
      auto invalidArtwork = named.serialize_plugin_state();
      const auto urlStart = std::search(invalidArtwork.begin(), invalidArtwork.end(),
                                        artworkUrl.begin(), artworkUrl.end());
      require(urlStart != invalidArtwork.end(), "The saved URL could not be found");
      *urlStart = 'x';
      require(!named.deserialize_plugin_state(invalidArtwork) && catalogRestore.save_state() == catalogState,
              "An invalid artwork URL changed the active rig");
      auto invalidNames = named.serialize_plugin_state();
      // The saved preference and the metadata tag precede the block count.
      require(invalidNames.size() > 8 && invalidNames[8] == 3, "Missing catalog name count");
      invalidNames[8] = 0;
      require(!named.deserialize_plugin_state(invalidNames) && catalogRestore.save_state() == catalogState,
              "Invalid metadata changed the active rig");

      // Rigs saved with the artwork-only metadata version still round-trip.
      pulp::format::HeadlessHost artworkHost(createTone3000);
      auto& artworkRig = static_cast<t3k::Processor&>(*artworkHost.processor());
      artworkRig.loadCatalogAsset(assetBytes(argv[1]), true, false, {},
                                  {"Artwork Rig", "Model", std::string(artworkUrl)});
      auto artworkState = artworkRig.serialize_plugin_state();
      require(named.deserialize_plugin_state(artworkState) && named.serialize_plugin_state() == artworkState &&
              named.blockNames(0).artwork == artworkUrl && named.blockNames(0).toneId == 0,
              "The artwork-only rig did not round-trip");

      // Rebuild a pre-metadata simple rig with two actual assets.
      std::vector<std::uint8_t> legacy{'T', '3', 'R', '1'};
      for (const auto* path : {argv[1], argv[2]}) {
        const auto bytes = assetBytes(path);
        for (unsigned shift = 0; shift < 32; shift += 8)
          legacy.push_back(static_cast<std::uint8_t>(bytes.size() >> shift));
        legacy.insert(legacy.end(), bytes.begin(), bytes.end());
      }
      require(named.deserialize_plugin_state(legacy) && named.blockCount() == 2 &&
              named.blockNames(0).tone.empty() && named.serialize_plugin_state() == legacy,
              "Legacy simple rig state did not round-trip");

      // Replace the second NAM, leaving the earlier NAM and interleaved IR
      // alone. The two NAMs use the same fixture bytes but have distinct slots.
      const auto selected = catalog.catalogReplaceTarget(2);
      require(selected.has_value(), "Could not target the selected catalog block");
      const auto selectedTrims = t3k::BlockSettings{.input = .45f, .output = .55f, .mix = .25f};
      require(catalog.setBlockSettings(2, selectedTrims), "Could not set selected block trims");
      catalog.loadCatalogAsset(assetBytes(argv[2]), false, false, selected);
      require(catalog.blockCount() == 3 && catalog.blockIsModel(0) &&
              !catalog.blockIsModel(1) && !catalog.blockIsModel(2),
              "Replacing the selected NAM modified an unrelated slot");
      require(catalog.blockSettings(0) == trims, "Replacement changed the earlier model trims");
      const auto replaced = catalog.blockSettings(2);
      require(replaced && replaced->input == selectedTrims.input && replaced->output == selectedTrims.output,
              "Cross-format replacement dropped the selected block trims");

      const auto targetBeforeMove = catalog.catalogReplaceTarget(2);
      require(catalog.moveBlock(2, 1), "Could not move the block during a pending replacement");
      const auto beforeStaleLoad = catalogHost.save_state();
      bool rejectedStaleTarget = false;
      try {
        catalog.loadCatalogAsset(assetBytes(argv[1]), true, false, targetBeforeMove);
      } catch (const std::runtime_error&) {
        rejectedStaleTarget = true;
      }
      require(rejectedStaleTarget && catalogHost.save_state() == beforeStaleLoad,
              "A stale replacement target modified the chain");
    }
    if (reorder)
      require(processor.moveBlock(processor.blockCount() - 1, 0),
              "Could not restore the original order for the removal check");
    require(processor.removeLastBlock(), "Could not remove the cabinet");
    require(processor.descriptor().tail_samples == 0, "Removed cabinet still reported a tail");
    require(processor.removeLastBlock(), "Could not remove the model");
    if (std::getenv("T3K_TEST_APPEND_NAM"))
      require(processor.removeLastBlock(), "Could not remove the appended model");
    require(!processor.removeLastBlock(), "An empty chain reported a removed block");
    processor.setGpuRequested(true);
    processor.loadCabinet(argv[2]);
    require(processor.blockCount() == 1, "Could not load a block for the new rig check");
    processor.clearBlocks();
    require(processor.blockCount() == 0 && processor.descriptor().tail_samples == 0 &&
            processor.gpuStatus().requested, "New rig retained a block or lost the GPU preference");
    std::cout << "New rig cleared the chain and preserved the GPU preference.\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
