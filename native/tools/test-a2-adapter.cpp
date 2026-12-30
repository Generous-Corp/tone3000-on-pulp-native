#include "src/A2Host.hpp"
#include "src/ChainRate.hpp"
#include "src/GpuStatusText.hpp"
#include "src/NamStage.hpp"
#include "A2AdmissionReport.hpp"
#include "A2Fixture.hpp"
#if T3K_HAS_A2_PROVIDER_API
#include "A2UncalibratedFixture.hpp"
#endif

#include <NAM/slimmable.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <numeric>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

void checkA2ProductionPath(); // test-a2-production-path.cpp

namespace {
using namespace t3k;
using Json = nlohmann::json;
using Bytes = std::vector<std::uint8_t>;
constexpr unsigned q = A2Model::blockSize;
using Audio = std::array<NAM_SAMPLE, q>;

void check(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

float signal(unsigned sample, unsigned lane) {
  return .08f * std::sin((sample + 13) * (.017f + lane * .003f));
}

Audio render(nam::DSP& cpu, Audio input) {
  Audio output{};
  NAM_SAMPLE* in[]{input.data()};
  NAM_SAMPLE* out[]{output.data()};
  cpu.process(in, out, q);
  return output;
}

#if T3K_HAS_A2_PROVIDER_API
using namespace pulp::gpu_audio;
// Without this counter the adapter would take every shadow for complete.
static_assert(requires(const GpuNeuralRealtimeNode& node) {
  { node.shadow_status() } noexcept;
  node.shadow_status().shadow_input_dropped;
});
// Every status with every recovery reason, for each way delivery can have
// stopped. Only a host interruption of a healthy provider allows a new start.
// A late block is counted. Anything else stays on the CPU, also a reason this
// build does not know and a report whose two recovery reads disagree.
void idleClassification() {
  using Action = NamStage::IdleAction;
  using enum GpuA2Refusal;
  using Recovery = GpuAudioRecoveryReason;
  const auto decide = [](Recovery before, GpuA2Status status, Recovery after, bool host, bool local) {
    return NamStage::idleAction({before, status, after}, host, local);
  };
  for (int value = 0; value < 256; ++value) {
    const auto reason = static_cast<GpuA2Refusal>(value);
    const GpuA2Status status{true, reason == None, reason};
    for (int second = 0; second < 256; ++second) {
      const auto recovery = static_cast<Recovery>(second);
      for (const bool host : {false, true}) {
        for (const bool local : {false, true}) {
          auto expected = Action::keep;
          if (reason == None && recovery == Recovery::None && (host || !local)) expected = Action::park;
          if (reason == DeadlineMissed && recovery == Recovery::ProviderFailure) expected = Action::late;
          if (reason == NoCallbackTiming && recovery == Recovery::ProviderFailure && host) expected = Action::park;
          if (reason == DeliveryStopped && recovery == Recovery::OfflineFence && host) expected = Action::park;
          check(decide(recovery, status, recovery, host, local) == expected,
                "A provider stop has the wrong idle recovery");
          for (int first = 0; first < 10; ++first)
            check(first == second || decide(static_cast<Recovery>(first), status, recovery, host, local) == Action::keep,
                  "A provider that stopped between two reads can restart");
        }
      }
    }
  }
  // A transport fault before or after the host stop. The SDK shows the same
  // refusal for each of them, and only the first cause stays.
  for (const auto fault : {Recovery::InputSaturated, Recovery::SequenceGap, Recovery::InvalidCallback})
    for (const bool host : {false, true})
      check(decide(fault, {true, false, DeliveryStopped}, fault, host, true) == Action::keep,
            "A transport fault can restart after a host stop");
  check(decide(Recovery::ProviderLost, {true, false, ProviderUnavailable}, Recovery::ProviderLost, true, true) == Action::keep &&
        decide(Recovery::ProviderFailure, {true, false, DeadlineMissed}, Recovery::ProviderLost, true, true) == Action::keep,
        "A lost provider can restart after a host stop");
  check(decide(Recovery::None, {true, false, None}, Recovery::None, true, true) == Action::keep &&
        decide(Recovery::None, {false, true, None}, Recovery::None, true, true) == Action::keep,
        "An inactive provider was taken for a running one");
}

std::unique_ptr<nam::DSP> selected(const Bytes& bytes, float size = 0) {
  auto cpu = nam::get_dsp(Json::parse(bytes));
  cpu->Reset(48000, q);
  dynamic_cast<nam::SlimmableModel&>(*cpu).SetSlimmableSize(size);
  return cpu;
}

struct Trace final : NamShadowObserver {
  std::array<GpuAudioCallbackTiming, 1024> timing{};
  unsigned blocks{}, shadowBlocks{}, offlineBlocks{}, teardowns{};
  std::atomic<bool>* offlineEntered = nullptr;
  bool beforeProcess() noexcept override { return true; }
  void afterProcess() noexcept override {}
  void startingTeardown() noexcept override {}
  void finishedTeardown() noexcept override { ++teardowns; }
  void beforeA2Block(const NamBlockTiming& block) noexcept override {
    if (blocks < timing.size()) timing[blocks] = block;
    ++blocks;
  }
  // The SDK refuses a block without timing before any GPU submission.
  void beforeA2ShadowBlock(const NamBlockTiming& block, bool offline) noexcept override {
    if (offline && offlineEntered) offlineEntered->store(true, std::memory_order_release);
    ++shadowBlocks;
    offlineBlocks += offline;
    timedAfterStop |= block.callback_start_ns != 0;
  }
  bool timedAfterStop = false;
};
#else
// No timed overload exists. Record the schedule separately from the real
// reserve DSP. These records are never counted as transport submissions.
struct Trace {
  std::array<a2::CallbackTiming, 1024> timing{};
  unsigned blocks{};
};
#endif
} // namespace

namespace t3k {
struct NamStageTestAccess {
  static bool renderingReserve(const GpuNam& adapter) noexcept {
    return adapter.usingReserve() && adapter.reserveOnly_ == !T3K_HAS_A2_PROVIDER_API;
  }

#if T3K_HAS_A2_PROVIDER_API
  // Inject only the historical activation. Leave the real SDK refusal,
  // transport, schedule and adapter protection untouched.
  static void simulatePriorActivation(GpuNam& node) {
    check(!node.a2Activated_ && !node.a2Protected_.load() && !node.reserveOnly_,
          "Refused diagnostic already activated or protected");
    node.a2Activated_ = true;
  }

  static constexpr unsigned historyBlocks = GpuNam::historyBlocks;
  static bool sdkWorkerRuns(const GpuNam& node) { return node.transport_.stats().worker_interactive_qos; }
  static bool ownWorkerRuns(const GpuNam& node) { return node.worker_.active(); }
  static bool workerStep(GpuNam& node) { return node.workerStep(); }
  static void yieldWorker(GpuNam& node) { node.yieldWorker(); }
  static std::unique_lock<std::mutex> holdWorkerTurn(GpuNam& node) { return std::unique_lock(node.workerTurn_); }

  // An A1 stage uses the same transport without callback timing.
  static void asA1(GpuNam& node, std::size_t warmBlocks) {
    node.a2_ = false;
    node.warmBlocks_ = warmBlocks;
  }
  static std::size_t warmBlocks(std::span<const std::uint8_t> bytes) {
    return GpuNam::historyBlocksOf(describeGpuModel(bytes));
  }
  static std::size_t warmBlocks(std::uint32_t kernel, std::vector<std::uint32_t> dilations) {
    GpuWaveNetModel model;
    model.dilations.push_back(std::move(dilations));
    model.layers.push_back({.kernel = kernel, .dilations = model.dilations.back()});
    return GpuNam::historyBlocksOf(model);
  }
  // The SDK counts misses since prepare. Only a new one is a missed block.
  static void checkMissCount(GpuNam& node) {
    struct Counter {
      std::uint64_t value = 0;
      std::uint64_t shadow_double_miss_blocks() const noexcept { return value; }
    } counter;
    const bool clean = node.missedDelivery(counter);
    counter.value = 1;
    const bool first = node.missedDelivery(counter), next = node.missedDelivery(counter);
    counter.value = 2;
    check(!clean && first && !next && node.missedDelivery(counter), "an old double miss counted as a new one");
    node.trackShadow(1, false);
    const bool gpuStale = node.staleShadow_;
    node.trackShadow(1, true);
    check(!gpuStale && node.staleShadow_, "a GPU block counted as a restarted shadow, or a shadow block did not");
  }

  // The next block then sees a different count, like after a full shadow queue.
  static void loseShadowInput(GpuNam& node) { ++node.priorShadowDrops_; }
  // This refused model has no GPU, so the shadow plays every block. Let the next
  // one count as the GPU's. Both have the same samples.
  static void nextFromGpu(GpuNam& node) {
    node.priorShadowPlayed_ = node.transport_.delivery_snapshot().cpu_fallback_blocks + 1;
  }

  // Keep a refused CPU model for observation, with no GPU worker or record.
  static std::unique_ptr<GpuNam> cpuOnly(const Bytes& bytes, nam::DSP& cpu, Trace& trace,
                                          pulp::gpu_audio::GpuA2HostSetup setup,
                                          A2Worker::Policy worker = nullptr) {
    using namespace pulp::gpu_audio;
    constexpr auto runtime = a2::providerConfig;
    auto state = GpuNam::makeCpuState(cpu, &trace);
    const auto kernel = GpuNam::makeKernel(*state);
    std::size_t index = SIZE_MAX;
    auto result = makeA2Request(bytes, 0, kernel, setup, {}, runtime.slots,
                                runtime.maxInflight, &index);
    check(result && index == 0, "CPU diagnostic did not select Lite");
    GpuNeuralRealtimeNode::Config config;
    config.family = NeuralFamily::Custom;
    config.model = std::move(result.model);
    config.channels = 1;
    config.lead_blocks = runtime.lead;
    config.capacity = runtime.ring;
    config.max_inflight = runtime.maxInflight;
    config.shadow_policy = GpuNam::ShadowPolicy::Inline;
    auto node = std::unique_ptr<GpuNam>(new GpuNam(std::move(config), std::move(state)));
    node->a2_ = true;
    check(node->prepare() && !node->gpu_kernel_available() && node->cpu_fallback_prepared() &&
              node->a2Status().requested && !node->a2Status().gpu_active &&
              node->a2Status().refusal == GpuA2Refusal::NoRecord,
          "diagnostic node must remain an uncalibrated CPU model");
    check(node->prepareReserve(Json::parse(bytes), index) &&
              (worker ? node->startA2Transport(runtime.lead, runtime.ring, worker)
                      : node->startTransport(runtime.lead, runtime.ring, false)),
          "could not prepare diagnostic delay path");
    return node;
  }
#else
  static std::unique_ptr<GpuNam> reserve(const Bytes& bytes) {
    return GpuNam::delayedCpu(bytes, a2::providerConfig.lead, 0, nullptr);
  }
#endif
};
} // namespace t3k

namespace {
constexpr unsigned modelRate = 48000;
constexpr unsigned stageDelay = (a2::providerConfig.lead + 1) * q;

// Independent frame clock for the pinned Lanczos converter. Its radius of
// 12 requires a strict 13-frame lookahead. Reset prefills the output
// resampler, then primes the input resampler to supply those model samples.
// The cumulative ceiling counts eligible model instants; each input slice
// can pop at most its own rate-converted ceiling per render invocation.
struct RateSchedule {
  unsigned rate, prepared;
  std::uint64_t hostSamples{}, modelFrames{};

  std::uint64_t stamp() const {
    return 900'000'000ULL + hostSamples * 1'000'000'000ULL / rate;
  }

  std::uint64_t advance(unsigned frames) {
    const auto before = modelFrames;
    if (rate == modelRate) {
      hostSamples += frames;
      modelFrames += frames;
      return frames;
    }
    constexpr unsigned lookahead = 13;
    const auto primedModel = lookahead + 1 + modelRate / rate;
    const auto usablePrefill = 1 + primedModel * rate / modelRate;
    for (unsigned offset = 0; offset < frames; offset += prepared) {
      const auto slice = std::min(prepared, frames - offset);
      hostSamples += slice;
      const auto eligible = ((hostSamples + usablePrefill) * modelRate + rate - 1) / rate - primedModel;
      const auto limit = (slice * modelRate + rate - 1) / rate;
      // The container requests a refill only when even the second model
      // instant is eligible, then pops up to the limit including the first.
      while (eligible >= modelFrames + 2)
        modelFrames += std::min<std::uint64_t>(eligible - modelFrames, limit);
    }
    return modelFrames - before;
  }
};

struct ChainWork {
  std::size_t modelFrames{};
  unsigned resamplerCalls{};
};

template <typename Render>
ChainWork processChain(ChainRate& chain, RateSchedule& schedule, unsigned frames, Render&& render) {
  const auto start = static_cast<unsigned>(schedule.hostSamples);
  const auto expectedFrames = schedule.advance(frames);
  ChainWork work;
  const auto input = [&](std::size_t i) { return signal(start + i, 1); };
  if (ChainRate::needsConversion(schedule.rate)) {
    chain.process(frames, input,
        [&](const float* in, float* wet, float* right, std::size_t count) {
          ++work.resamplerCalls;
          work.modelFrames += count;
          std::copy_n(in, count, wet);
          render(std::span<float>{wet, count});
          std::copy_n(wet, count, right);
        },
        [](std::size_t, float, float) {});
  } else {
    std::array<float, 256> buffer{};
    for (std::size_t offset = 0; offset < frames; offset += buffer.size()) {
      const auto count = std::min<std::size_t>(buffer.size(), frames - offset);
      for (std::size_t i = 0; i < count; ++i) buffer[i] = input(offset + i);
      render(std::span<float>{buffer}.first(count));
      work.modelFrames += count;
    }
  }
  if (work.modelFrames != expectedFrames) {
    std::cerr << "rate=" << schedule.rate << " prepared=" << schedule.prepared
              << " host_start=" << start << " frames=" << frames
              << " expected_model_frames=" << expectedFrames << " actual=" << work.modelFrames << '\n';
    throw std::runtime_error("chain lost or invented model frames");
  }
  return work;
}

std::pair<unsigned, unsigned> reducedPeriod(unsigned rate, unsigned frames) {
  const auto numerator = frames * modelRate;
  const auto denominator = rate * q;
  const auto divisor = std::gcd(numerator, denominator);
  return {denominator / divisor, numerator / divisor};
}

struct HostCell {
  a2::Host host;
  Trace trace;
#if T3K_HAS_A2_PROVIDER_API
  std::unique_ptr<nam::DSP> cpu;
#else
  a2::CallbackSchedule schedule;
#endif
  std::unique_ptr<GpuNam> adapter;
  std::size_t inputFrames{};
  std::size_t startupPadding{};
  std::uint64_t expectedGap{};
  std::uint32_t expectedMaxBlocks{};

  HostCell(const Bytes& bytes, unsigned rate, unsigned frames,
           [[maybe_unused]] A2Worker::Policy worker = nullptr) {
    const auto prepared = a2::prepareCallbackTiming(rate, frames);
    const auto numerator = static_cast<std::uint64_t>(frames) * modelRate;
    const auto denominator = static_cast<std::uint64_t>(rate) * q;
    const auto callbacks = std::max<std::uint64_t>(1, denominator / numerator);
    expectedGap = 1'000'000'000ULL * callbacks * frames / rate;
    expectedMaxBlocks = static_cast<std::uint32_t>((numerator + denominator - 1) / denominator);
    check(prepared && prepared.steady_callback_gap_ns == 1'000'000'000ULL * frames / rate &&
              prepared.min_callback_gap_ns == expectedGap &&
              prepared.max_blocks_per_callback == expectedMaxBlocks,
          "wrong nominal period, dispatch gap or callback limit");
    host.select(a2::SelectedTier{A2Model::Kind::Lite, 0});
#if T3K_HAS_A2_PROVIDER_API
    cpu = selected(bytes);
    for (const auto request : {std::span<const std::uint8_t>{}, std::span<const std::uint8_t>{bytes}}) {
      const auto refused = host.prepare(rate, static_cast<int>(frames), 0, *cpu,
                                        request, a2::providerConfig, &trace);
      const auto status = host.status(nullptr);
      const auto expected = fixtures::expectedA2Refusal(currentA2RecordId(A2CalibrationKind::Lite));
      check(!refused && !status.eligible && !status.providerActive && status.reason == expected &&
                status.explanation.detail == explainA2Gpu(expected).detail &&
                host.admissionId().empty() && status.tier && status.tier->kind == A2Model::Kind::Lite,
            "Host::prepare did not retain the absent-calibration refusal");
    }
    GpuA2HostSetup setup{};
#if defined(T3K_HAS_A2_MEASURED_TIMING_APPROVALS) && T3K_HAS_A2_MEASURED_TIMING_APPROVALS
    // Exercise the actual SDK layout even when the test binary has no resources.
    check(prepared.applyTo(setup), "SDK cannot retain both A2 callback gaps");
#else
    prepared.applyTo(setup);
#endif
    setup.instances = 4;
    adapter = NamStageTestAccess::cpuOnly(bytes, *cpu, trace, setup, worker);
#else
    check(!host.admitted() && host.status(nullptr).reason == "sdk_unavailable",
          "diagnostic SDK claimed A2 admission");
    schedule = a2::CallbackSchedule(prepared);
    adapter = NamStageTestAccess::reserve(bytes);
    check(adapter != nullptr, "could not prepare delayed CPU reserve");
#endif
    startupPadding = adapter->latencySamples();
    check(startupPadding == stageDelay, "CPU diagnostic did not use the A2 lead and adapter delay");
  }

  bool reserveAfterStop(const GpuRigProtection& protection, std::uint64_t before) const {
    if (!NamStageTestAccess::renderingReserve(*adapter)) return false;
#if T3K_HAS_A2_PROVIDER_API
    return protection.protectedCpuBlocks.load() > before;
#else
    // There is no timed transport in this build. Its delayed reserve must
    // continue playing without counting a simulated provider dropout.
    return schedule.stopped() && protection.protectedCpuBlocks.load() == before;
#endif
  }

  void beginCallback(std::uint64_t stamp, unsigned frames, bool realtime) {
#if T3K_HAS_A2_PROVIDER_API
    host.beginCallback(*adapter, stamp, frames, realtime);
#else
    schedule.beginCallback(stamp, frames, realtime);
#endif
  }

  NamBlockTiming timing(std::size_t count, std::size_t remaining) {
#if T3K_HAS_A2_PROVIDER_API
    return host.timing(*adapter, count, remaining);
#else
    const auto block = schedule.slice(adapter->pendingFrames(), count, remaining).next();
    if (block.valid) {
      check(trace.blocks < trace.timing.size(), "schedule trace full");
      trace.timing[trace.blocks++] = block;
    }
    return {};
#endif
  }
};

struct SubmissionBound {
  std::int64_t delta{}, minimum{}, maximum{};
  bool accept(unsigned rate, unsigned frames, unsigned blocks) {
    const auto unit = static_cast<std::int64_t>(rate) * q;
    delta += unit * blocks - static_cast<std::int64_t>(frames) * modelRate;
    minimum = std::min(minimum, delta);
    maximum = std::max(maximum, delta);
    // Every prefix must admit the same initial phase. Check both holding
    // back and catching up, including every zero-block callback.
    return maximum - minimum < unit;
  }
};

// Verify the adapter's wet timeline directly against a separate, prewarmed
// NAM DSP, with the expected fixed delay in model frames.
struct DelayedReference {
  explicit DelayedReference(const Json& tier) : cpu(nam::get_dsp(tier)), wet(stageDelay) {
    cpu->ResetAndPrewarm(modelRate, q);
  }

  void compare(const NAM_SAMPLE* input, const NAM_SAMPLE* output, std::size_t count) {
    for (std::size_t i = 0; i < count; ++i) {
      const auto sample = static_cast<float>(output[i]);
      check(std::abs(sample - wet[position]) <= tolerance, "serial CPU wet output lost its delayed DSP history");
      peak = std::max(peak, std::abs(sample));
      pending[position % q] = input[i];
      if (++position % q == 0) {
        const auto block = render(*cpu, pending);
        wet.insert(wet.end(), block.begin(), block.end());
      }
    }
  }

  std::unique_ptr<nam::DSP> cpu;
  std::vector<float> wet;
  Audio pending{};
  std::size_t position{};
  float peak{};
  // After a stop the reserve renders partial blocks, so matrix shapes differ.
  float tolerance{};
};

// The CPU shadow plays on until the reserve has seen one full history.
constexpr unsigned callbacksPastWarming = 70;

void runStage(HostCell& cell, std::span<float> samples, unsigned sliceFrames, std::uint64_t stamp,
              GpuRigProtection& protection, bool stopped, DelayedReference* reference = nullptr) {
  const auto before = cell.trace.blocks;
  const auto due = (cell.inputFrames % q + samples.size()) / q;
  cell.startupPadding -= std::min(cell.startupPadding, samples.size());
  for (std::size_t offset = 0; offset < samples.size(); offset += sliceFrames) {
    const auto n = std::min<std::size_t>(sliceFrames, samples.size() - offset);
    Audio in{}, out{};
    std::copy_n(samples.data() + offset, n, in.data());
    const auto pending = cell.inputFrames % q;
    const auto start = cell.trace.blocks;
    const auto timing = cell.timing(n, samples.size() - offset);
    cell.adapter->processBlock(in.data(), out.data(), n, protection, timing);
    cell.inputFrames += n;
    check(cell.trace.blocks - start == (stopped ? 0u : (pending + n) / q),
          "adapter held, invented or failed to suppress a complete quantum in its stage slice");
    check(cell.adapter->pendingFrames() == cell.inputFrames % q,
          "adapter carried the wrong partial model block");
    check(std::all_of(out.begin(), out.begin() + n, [](auto x) { return std::isfinite(x); }),
          "adapter returned non-finite wet audio");
    if (reference) reference->compare(in.data(), out.data(), n);
    std::copy_n(out.data(), n, samples.data() + offset);
  }
  const auto submitted = cell.trace.blocks - before;
  check(submitted == (stopped ? 0u : due), "adapter submission count differed from the slice train");
  check(cell.trace.blocks <= cell.trace.timing.size(), "observer capacity exceeded");
  for (unsigned i = 0; i < submitted; ++i) {
    const auto& seen = cell.trace.timing[before + i];
    if (seen.callback_start_ns != stamp || seen.min_callback_gap_ns != cell.expectedGap ||
        seen.max_blocks_per_callback != cell.expectedMaxBlocks || seen.blocks_after != submitted - i - 1) {
      std::cerr << "stamp/gap/limit/after expected=" << stamp << '/' << cell.expectedGap << '/'
                << cell.expectedMaxBlocks << '/' << submitted - i - 1
                << " actual=" << seen.callback_start_ns << '/' << seen.min_callback_gap_ns << '/'
                << seen.max_blocks_per_callback << '/' << seen.blocks_after << '\n';
      throw std::runtime_error("per-quantum outer timestamp, callback limit or countdown changed");
    }
  }
  check(!cell.adapter->delivery().gpu_blocks && !protection.dropouts.load(),
        "CPU timing diagnostic reported a GPU delivery or dropout");
}

ChainWork runHostCallback(HostCell& cell, ChainRate& chain, RateSchedule& schedule, unsigned actual,
                          GpuRigProtection& protection, bool realtime, bool stopped,
                          DelayedReference* reference = nullptr) {
  const auto stamp = schedule.stamp();
  const auto timelineBefore = schedule.modelFrames;
  const auto inputBefore = cell.inputFrames;
  const auto before = cell.trace.blocks;
  const auto phase = inputBefore % q;
  check(cell.adapter->pendingFrames() == phase, "adapter lost the incoming rate phase");
  cell.beginCallback(stamp, actual, realtime);
  const auto work = processChain(chain, schedule, actual, [&](std::span<float> samples) {
    runStage(cell, samples, schedule.prepared, stamp, protection, stopped, reference);
  });
  const auto expected = schedule.modelFrames - timelineBefore;
  check(cell.inputFrames - inputBefore == expected &&
            cell.adapter->pendingFrames() == (inputBefore + expected) % q &&
            cell.trace.blocks - before == (stopped ? 0u : (phase + expected) / q),
        "host dispatch or remainder disagreed with the independent rate clock");
  return work;
}

void rateCell(const Bytes& bytes, unsigned rate, unsigned frames) {
  const auto [periodCallbacks, periodBlocks] = reducedPeriod(rate, frames);
  ChainRate chain;
  chain.prepare(rate, static_cast<int>(frames));
  RateSchedule schedule{rate, frames};
  HostCell cell(bytes, rate, frames);
  GpuRigProtection protection;
  SubmissionBound bound;
  unsigned resamplerCalls = 0;
  unsigned doubleCallbacks = 0;
  const auto step = [&] {
    const auto before = cell.trace.blocks;
    const auto work = runHostCallback(cell, chain, schedule, frames, protection, true, false);
    const auto observed = cell.trace.blocks - before;
    check(bound.accept(rate, frames, observed), "adapter exceeded a contiguous callback-window bound");
    check(work.resamplerCalls == (ChainRate::needsConversion(rate) ? 1u : 0u),
          "steady callback had an unexpected number of resampler invocations");
    resamplerCalls += work.resamplerCalls;
    if (observed == 2) ++doubleCallbacks;
  };
  // Two startup callbacks establish the pinned converter's steady phase.
  // Measure two complete reduced periods without resetting either phase.
  step();
  step();
  const auto carried = schedule.modelFrames % q;
  const auto startupDoubles = doubleCallbacks;
  for (unsigned period = 0; period < 2; ++period) {
    const auto before = cell.trace.blocks;
    const auto framesBefore = cell.inputFrames;
    for (unsigned i = 0; i < periodCallbacks; ++i) step();
    check(cell.trace.blocks - before == periodBlocks &&
              cell.inputFrames - framesBefore == periodBlocks * q &&
              cell.adapter->pendingFrames() == carried,
          "complete steady period lost blocks, model frames or carried phase");
  }
  const auto expectedDoubles = periodBlocks > periodCallbacks ? 2 * (periodBlocks - periodCallbacks) : 0u;
  check(doubleCallbacks - startupDoubles == expectedDoubles, "steady train lost or invented a double dispatch");
  std::cout << "rate_cell=" << rate << " frames=" << frames << " callbacks=" << 2 + 2 * periodCallbacks
            << " blocks=" << cell.trace.blocks << " model_frames=" << cell.inputFrames
            << " steady_period=" << periodCallbacks << "/" << periodBlocks << " periods=2"
            << " carried_phase=" << carried << " steady_double_callbacks=" << doubleCallbacks - startupDoubles
            << " resampler_calls=" << resamplerCalls << '\n';
}

// The transport consumes result k when k + lead is submitted. Playback comes
// one quantum later. Compare those outer callback boundaries on four
// independent streams. No provider deadlines are measured.
void coincidentDeadlines(const Bytes& bytes, const Json& tier, unsigned rate, unsigned frames) {
  constexpr unsigned lanes = 4, lead = a2::providerConfig.lead;
  std::array<ChainRate, lanes> chains;
  std::array<GpuRigProtection, lanes> guards;
  RateSchedule clock{rate, frames};
  const auto [period, blocks] = reducedPeriod(rate, frames);
  const auto shortest = lead * period / blocks;
  const auto calls = period + (lead + 2) * ((period + blocks - 1) / blocks) + 1;
  // Cold start, replace the adapters at a live converter phase, then reset
  // both. A new node has no outstanding deadlines or carried model frames.
  for (unsigned epoch = 0; epoch < 3; ++epoch) {
    if (epoch != 1) {
      for (auto& chain : chains) chain.prepare(rate, static_cast<int>(frames));
      clock = {rate, frames};
    }
    const auto origin = clock.modelFrames;
    if (epoch == 1 && period != 1)
      check(origin % q != 0, "warm replacement did not discard a partial quantum");
    std::array<std::unique_ptr<HostCell>, lanes> cells;
    std::array<std::unique_ptr<DelayedReference>, lanes> references;
    for (unsigned lane = 0; lane < lanes; ++lane) {
      cells[lane] = std::make_unique<HostCell>(bytes, rate, frames);
      references[lane] = std::make_unique<DelayedReference>(tier);
      guards[lane].reset();
    }
    SubmissionBound bound;
    std::vector<unsigned> arrivals;
    unsigned minimum = UINT32_MAX, doubleDeadlines = 0;
    for (unsigned call = 0; call < calls; ++call) {
      const auto stamp = clock.stamp();
      const auto before = arrivals.size();
      const auto previous = clock;
      clock.advance(frames);
      const auto due = (clock.modelFrames - origin) / q;
      check(bound.accept(rate, frames, static_cast<unsigned>(due - before)),
            "reset changed the block clock within one preparation");
      for (unsigned lane = 0; lane < lanes; ++lane) {
        auto schedule = previous;
        auto& cell = *cells[lane];
        cell.beginCallback(stamp, frames, true);
        processChain(chains[lane], schedule, frames, [&](std::span<float> samples) {
          for (auto& sample : samples) sample *= static_cast<float>(lane + 1);
          // Force different stage splits within the same outer callback.
          runStage(cell, samples, std::min(frames, 17u + lane * 37u), stamp,
                   guards[lane], false, references[lane].get());
        });
        check(cell.trace.blocks == due && cell.inputFrames == clock.modelFrames - origin,
              "one instance submitted outside the last-sample callback");
        for (auto i = before; i < due; ++i) {
          const auto& seen = cell.trace.timing[i];
          check(seen.callback_start_ns == stamp && seen.blocks_after == due - i - 1,
                "coincident reads acquired different stamps or countdowns");
          if (i >= lead) {
            const auto submitted = cell.trace.timing[i - lead].callback_start_ns;
            const auto distance = call - arrivals[i - lead];
            check(seen.callback_start_ns - submitted >=
                      1'000'000'000ULL * distance * frames / rate,
                  "coincident read shortened a lane's nominal lead");
          }
        }
      }
      if (before >= lead && due == before + 2) ++doubleDeadlines;
      for (auto i = before; i < due; ++i) {
        if (i >= lead) minimum = std::min(minimum, call - arrivals[i - lead]);
        arrivals.push_back(call);
      }
    }
    check(minimum == shortest && (doubleDeadlines != 0) == (blocks > period),
          "four-stream earliest read or double deadline disagreed with the nominal clock");
    for (const auto& reference : references)
      check(reference->peak > 1.e-6f, "four-stream reset never reached live wet audio");
  }
  std::cout << "coincident_instances=4 rate=" << rate << " frames=" << frames
            << " earliest_read_callbacks=" << shortest << " preparations=3\n";
}

void stoppedHostCallback(const Bytes& bytes, const Json& tier, unsigned actual, bool realtime, unsigned expectedCrossings) {
  constexpr unsigned rate = 44100, prepared = 128;
  ChainRate chain;
  chain.prepare(rate, prepared);
  RateSchedule schedule{rate, prepared};
  GpuRigProtection protection;
  auto cell = std::make_unique<HostCell>(bytes, rate, prepared);
  DelayedReference reference(tier);
  reference.tolerance = 1.e-6f;
  // Make all stop cases enter with live history and a partial quantum.
  for (unsigned i = 0; i < stageDelay / q + 2; ++i)
    runHostCallback(*cell, chain, schedule, prepared, protection, true, false, &reference);
  const auto pending = cell->adapter->pendingFrames();
  check(pending > 0 && pending < q && cell->trace.blocks > stageDelay / q,
        "stop fixture did not reach a live partial quantum");
  const auto before = cell->trace.blocks;
  const auto work = runHostCallback(*cell, chain, schedule, actual, protection, realtime, true, &reference);
  const auto crossed = (pending + work.modelFrames) / q;
  check(crossed == expectedCrossings &&
            work.resamplerCalls == (actual + prepared - 1) / prepared,
        "stop fixture missed an immediate quantum crossing or conversion slice");
  for (unsigned i = 0; i < callbacksPastWarming; ++i)
    runHostCallback(*cell, chain, schedule, prepared, protection, true, true, &reference);
  check(cell->trace.blocks == before && cell->reserveAfterStop(protection, 0),
        "stopped adapter resumed on steady callbacks or lost the reserve path");
#if T3K_HAS_A2_PROVIDER_API
  check(cell->trace.shadowBlocks == 50 && !cell->trace.timedAfterStop,
        "a stopped stage offered the GPU more work or missed the 50-block history");
#endif

  // Keep the converter's phase. Only a newly prepared adapter may submit.
  cell = std::make_unique<HostCell>(bytes, rate, prepared);
  const auto stamp = schedule.stamp();
  cell->beginCallback(stamp, prepared, true);
  const auto fresh = processChain(chain, schedule, prepared, [&](std::span<float> samples) {
    runStage(*cell, samples, prepared, stamp, protection, false);
  });
  check(fresh.modelFrames >= q && cell->trace.blocks == fresh.modelFrames / q &&
            cell->adapter->pendingFrames() == fresh.modelFrames % q,
        "fresh adapter did not resume with its own phase");
  std::cout << "stopped_host_callback=" << actual << " realtime=" << realtime
            << " pending=" << pending << " crossed=" << crossed << " resampler_calls=" << work.resamplerCalls
            << " blocks_at_stop=0 steady_resumptions=0 fresh_blocks=" << cell->trace.blocks
            << '\n';
}

// Compose the callback schedule, two independent CPU-only GpuNam
// adapters and one continuously running ChainRate. The harness supplies
// enabled-stage selection and replacement. With no calibration Host refuses
// admission, so this cannot drive the Processor's admitted NamStage path or
// exercise its live rig publication, gain ramps, or plugin-host scheduling.
void serialHostTiming(const Bytes& bytes, const Json& tier) {
  constexpr unsigned rate = 44100, prepared = 128;
  ChainRate chain;
  chain.prepare(rate, prepared);
  RateSchedule schedule{rate, prepared};
  GpuRigProtection protection;
  auto upstream = std::make_unique<HostCell>(bytes, rate, prepared);
  auto downstream = std::make_unique<HostCell>(bytes, rate, prepared);
  auto upstreamReference = std::make_unique<DelayedReference>(tier);
  auto downstreamReference = std::make_unique<DelayedReference>(tier);
  unsigned converterCalls = 0;
  std::size_t trimmedFrames = 0;
  bool downstreamStopped = false;

  const auto step = [&](bool firstEnabled, bool secondEnabled) {
    const auto stamp = schedule.stamp();
    const auto upstreamBefore = upstream->inputFrames;
    const auto downstreamBefore = downstream->inputFrames;
    const auto firstSubmissions = upstream->trace.blocks;
    const auto secondSubmissions = downstream->trace.blocks;
    if (firstEnabled) upstream->beginCallback(stamp, prepared, true);
    if (secondEnabled) downstream->beginCallback(stamp, prepared, true);
    const auto work = processChain(chain, schedule, prepared, [&](std::span<float> samples) {
      std::size_t padding = 0;
      if (firstEnabled) {
        padding = std::min(upstream->startupPadding, samples.size());
        runStage(*upstream, samples, prepared, stamp, protection, false, upstreamReference.get());
      }
      if (secondEnabled) {
        trimmedFrames += padding;
        runStage(*downstream, samples.subspan(padding), prepared, stamp, protection,
                 downstreamStopped, downstreamReference.get());
      }
    });
    const auto available = firstEnabled && upstreamBefore < stageDelay
        ? work.modelFrames - std::min(work.modelFrames, stageDelay - upstreamBefore)
        : work.modelFrames;
    const auto expectedFirst = upstreamBefore + (firstEnabled ? work.modelFrames : 0);
    const auto expectedSecond = downstreamBefore + (secondEnabled ? available : 0);
    check(upstream->inputFrames == expectedFirst && downstream->inputFrames == expectedSecond &&
              upstream->adapter->pendingFrames() == expectedFirst % q &&
              downstream->adapter->pendingFrames() == expectedSecond % q &&
              upstream->trace.blocks - firstSubmissions == expectedFirst / q - upstreamBefore / q &&
              downstream->trace.blocks - secondSubmissions ==
                  (downstreamStopped ? 0 : expectedSecond / q - downstreamBefore / q),
          "serial startup or bypass moved a stage's frame or dispatch timeline");
    check(work.resamplerCalls == 1, "serial edit interrupted conversion");
    converterCalls += work.resamplerCalls;
  };

  for (unsigned i = 0; i < 12; ++i) step(true, true);
  check(trimmedFrames == stageDelay && upstreamReference->peak > 1.e-6f &&
            downstreamReference->peak > 1.e-6f && downstream->adapter->pendingFrames() > 0,
        "serial fixture did not reach two live stages after upstream delay");

  // Bypass downstream with upstream and conversion still advancing. A
  // fresh downstream starts from zero even though its source is already live.
  for (unsigned i = 0; i < 5; ++i) step(true, false);
  downstream = std::make_unique<HostCell>(bytes, rate, prepared);
  downstreamReference = std::make_unique<DelayedReference>(tier);
  step(true, true);
  check(downstream->trace.blocks == 1 && downstreamReference->peak == 0.0f,
        "fresh downstream inherited pending samples or the old wet tail");
  for (unsigned i = 0; i < 11; ++i) step(true, true);

  // Bypass upstream so the retained downstream receives converted dry input.
  // Upstream replacement interrupts an already live downstream clock.
  // Keep the partial quantum but never resume transport across that gap.
  for (unsigned i = 0; i < 5; ++i) step(false, true);
  const auto retained = downstream->adapter->pendingFrames();
  check(retained > 0 && downstreamReference->peak > 1.e-6f, "retained downstream fixture was idle");
  upstream = std::make_unique<HostCell>(bytes, rate, prepared);
  upstreamReference = std::make_unique<DelayedReference>(tier);
  downstreamStopped = true;
  downstreamReference->tolerance = 1.e-6f;
  const auto protectedBefore = protection.protectedCpuBlocks.load();
  step(true, true);
  check(downstream->adapter->pendingFrames() == retained && upstreamReference->peak == 0.0f,
        "fresh upstream leaked its old wet tail or reset downstream phase");
  for (unsigned i = 0; i < callbacksPastWarming; ++i) step(true, true);
  check(trimmedFrames == 2 * stageDelay && upstreamReference->peak > 1.e-6f &&
            downstream->reserveAfterStop(protection, protectedBefore),
        "serial restart lost upstream wet signal or downstream CPU protection");
  std::cout << "serial_cpu_nodes=2 shared_outer_stamp=1 real_wet_delay=" << stageDelay
            << " trimmed_model_frames=" << trimmedFrames << " fresh_reenable=2 retained_phase=" << retained
            << " resampler_calls=" << converterCalls << " processor_integration=0\n";
}

// Reproduce two serial delayed stages before an A2 stage at the small 44.1 kHz
// host cells. The first 768 model frames belong to upstream startup padding.
// The converter must be allowed to produce leading zero-dispatch callbacks and
// a trimmed first observed render before the A2 phase becomes constrained.
void trimmedSerialStartup(const Bytes& bytes, const Json& tier, unsigned frames) {
  constexpr unsigned rate = 44100, upstreamPadding = 768;
  ChainRate chain;
  chain.prepare(rate, static_cast<int>(frames));
  RateSchedule schedule{rate, frames};
  HostCell cell(bytes, rate, frames);
  GpuRigProtection protection;
  DelayedReference reference(tier);
  const auto [periodCallbacks, periodBlocks] = reducedPeriod(rate, frames);
  std::size_t padding = upstreamPadding;
  unsigned zeroDispatchCallbacks = 0;
  unsigned firstTotal = 0, firstTrim = 0, firstDelivered = 0;
  bool sawFirst = false;

  for (unsigned callback = 0; callback < 4 * periodCallbacks + 32; ++callback) {
    const auto stamp = schedule.stamp();
    cell.beginCallback(stamp, frames, true);
    const auto work = processChain(chain, schedule, frames, [&](std::span<float> samples) {
      const auto trim = std::min(padding, samples.size());
      if (!sawFirst && trim < samples.size()) {
        sawFirst = true;
        firstTotal = static_cast<unsigned>(samples.size());
        firstTrim = static_cast<unsigned>(trim);
        firstDelivered = static_cast<unsigned>(samples.size() - trim);
      }
      padding -= trim;
      if (trim == samples.size()) {
        ++zeroDispatchCallbacks;
        return;
      }
      runStage(cell, samples.subspan(trim), frames, stamp, protection, false, &reference);
    });
    check(work.resamplerCalls == 1, "trimmed startup interrupted the real converter");
  }

  const auto expectedTotal = frames == 32 ? 35u : 70u;
  const auto expectedDelivered = frames == 32 ? 34u : 69u;
  check(padding == 0 && zeroDispatchCallbacks > 0 && sawFirst,
        "trimmed startup did not reach a visible render after leading empty callbacks");
  check(firstTotal == expectedTotal && firstTrim == 1 && firstDelivered == expectedDelivered,
        "trimmed startup changed the pinned first observed converter render");
  check(cell.trace.blocks >= 4 * periodBlocks,
        "trimmed startup did not run through multiple converter phase periods");
  std::cout << "trimmed_serial_startup rate=" << rate << " frames=" << frames
            << " upstream_padding=" << upstreamPadding << " zero_dispatch_callbacks="
            << zeroDispatchCallbacks << " first_render=" << firstTotal << "-" << firstTrim
            << "=" << firstDelivered << " phase_periods=4\n";
}

void stoppedStageStatus() {
  static_assert(std::is_nothrow_move_constructible_v<NamStage> &&
                std::is_nothrow_move_assignable_v<NamStage>);
  // Unit input only. Even an active provider snapshot must yield to the
  // local stop. This check also runs without the timed provider SDK.
  constexpr auto cell = a2::prepareCallbackTiming(modelRate, 32);
  for (bool realtime : {false, true}) {
    a2::CallbackSchedule schedule(cell);
    check(schedule.beginCallback(1, 32, true) &&
              !schedule.beginCallback(cell.steady_callback_gap_ns, 32, realtime),
          "expected offline or early schedule stop");
    a2::StageStatus stage{.eligible = true, .providerActive = true};
    stage.noteScheduleStop(schedule.earlyCallback());
    check(!stage.eligible && !stage.providerActive, "provider activity masked a schedule stop");
    if (realtime) {
      check(stage.reason == "early_callback" && stage.explanation.summary == "A2 callback too early" &&
                stage.explanation.detail.find("Using CPU") != std::string_view::npos,
            "early callback lost its CPU explanation");
    } else {
      check(stage.reason == "delivery_stopped" && !stage.earlyCallback.observed_ns &&
                !stage.earlyCallback.required_ns, "offline stop invented a short gap");
    }
  }
}

#if T3K_HAS_A2_PROVIDER_API
// Host::prepare normally catches these records before creating a node. Exercise
// the real SDK factory too, including the return of the borrowed DSP to CPU use.
void refusedAtCreation(const Bytes& bytes, const Json& document) {
  GpuA2HostSetup setup{};
  a2::prepareCallbackTiming(modelRate, q).applyTo(setup);
  setup.instances = 4;
  constexpr std::string_view truncated = "{";
  const auto missing = read_gpu_a2_calibration({});
  const auto damaged = read_gpu_a2_calibration(std::as_bytes(std::span(truncated)));
  check(!missing.calibration && missing.refusal == GpuA2Refusal::NoRecord,
        "SDK did not report missing calibration");
  check(!damaged.calibration && damaged.refusal == GpuA2Refusal::UnreadableRecord,
        "SDK did not reject truncated calibration");
  for (const auto size : {0.0f, 1.0f}) {
    for (const auto& record : {missing, damaged}) {
      auto cpu = selected(bytes, size);
      Trace trace;
      std::string_view problem;
      auto refusal = GpuA2Refusal::NotPrepared;
      const auto node = GpuNam::createA2(bytes, size, *cpu, setup, record, a2::providerConfig,
                                        problem, refusal, &trace);
      check(!node && refusal == record.refusal && problem == explainA2Gpu(gpu_a2_refusal_name(refusal)).detail,
            "createA2 did not preserve the calibration refusal");
      check(trace.teardowns == 1 && !trace.blocks && !trace.shadowBlocks,
            "refused node did not release the DSP before fallback");

      // Follow NamStage's zero-delay CPU path. Compare to the child directly,
      // so selecting the wrong sibling cannot also change the reference.
      cpu->ResetAndPrewarm(modelRate, q);
      dynamic_cast<nam::SlimmableModel&>(*cpu).SetSlimmableSize(size);
      const auto index = static_cast<std::size_t>(size);
      auto reference = nam::get_dsp(document.at("config").at("submodels").at(index).at("model"));
      reference->ResetAndPrewarm(modelRate, q);
      double peak = 0;
      for (unsigned block = 0; block < 8; ++block) {
        Audio in{};
        for (unsigned i = 0; i < q; ++i) in[i] = signal(block * q + i, 0);
        const auto actual = render(*cpu, in);
        check(actual == render(*reference, in), "refused A2 changed the selected CPU output");
        for (const auto sample : actual) {
          check(std::isfinite(sample), "refused A2 produced non-finite CPU output");
          peak = std::max(peak, std::abs(static_cast<double>(sample)));
        }
      }
      check(peak > 1.e-6, "refused A2 produced silent CPU output");
      std::cout << "a2_factory_refusal=" << gpu_a2_refusal_name(refusal)
                << " tier=" << (index ? "full" : "lite") << " cpu_peak=" << peak << " cpu_error=0\n";
    }
  }
}

void refusedAfterActivation(const Bytes& bytes, const Json& tier) {
  HostCell cell(bytes, modelRate, q);
  GpuRigProtection protection;
  DelayedReference reference(tier);
  // A deliberately refused CPU transport can submit for timing diagnostics.
  // The same SDK status after activation must stop before the next submit,
  // even during lead padding. No status reader or schedule stop is needed.
  for (unsigned block = 0; block < 8; ++block) {
    const auto stamp = 900'000'000ULL + block * 3'000'000ULL;
    cell.beginCallback(stamp, q, true);
    if (block == 1) NamStageTestAccess::simulatePriorActivation(*cell.adapter);
    std::array<float, q> samples{};
    for (unsigned i = 0; i < q; ++i) samples[i] = signal(block * q + i, 0);
    runStage(cell, samples, q, stamp, protection, block >= 1, &reference);
  }
  check(cell.trace.blocks == 1 && cell.adapter->a2Status().refusal == GpuA2Refusal::NoRecord &&
            cell.reserveAfterStop(protection, 0) && reference.peak > 1.e-6f &&
            cell.adapter->latencySamples() == stageDelay,
        "Activated adapter ignored SDK refusal or lost delayed CPU audio");
  std::cout << "sdk_refusal=no_record simulated_prior_activation=1 diagnostic_submissions="
            << cell.trace.blocks << " reserve_blocks=" << protection.protectedCpuBlocks.load() << '\n';
}

// Either thread drives the same transport. The model is refused, so this
// proves selection, audio and teardown, not GPU delivery.
void workerSelection(const Bytes& bytes, const Json& tier) {
  const auto run = [&](A2Worker::Policy policy) {
    Trace trace;
    auto cpu = selected(bytes);
    GpuA2HostSetup setup{};
    a2::prepareCallbackTiming(modelRate, q).applyTo(setup);
    setup.instances = 4;
    auto adapter = NamStageTestAccess::cpuOnly(bytes, *cpu, trace, setup, policy);
    const auto mode = adapter->a2WorkerMode();
    // The SDK worker reports its class from its own thread.
    for (unsigned i = 0; i < 1000 && mode == A2WorkerMode::sdk_fallback &&
                         !NamStageTestAccess::sdkWorkerRuns(*adapter); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    check(NamStageTestAccess::ownWorkerRuns(*adapter) == (mode == A2WorkerMode::realtime) &&
              NamStageTestAccess::sdkWorkerRuns(*adapter) == (mode == A2WorkerMode::sdk_fallback),
          "A2 transport had no worker or two");
    DelayedReference reference(tier);
    GpuRigProtection protection;
    for (unsigned block = 0; block < 40; ++block) {
      std::array<NAM_SAMPLE, q> input{}, output{};
      for (unsigned i = 0; i < q; ++i) input[i] = signal(block * q + i, 0);
      adapter->processBlock(input.data(), output.data(), q, protection,
                            {900'000'000ULL + block * 2'666'667ULL, 2'666'666, 0, 1});
      reference.compare(input.data(), output.data(), q);
    }
    check(reference.peak > 0, "worker selection test had no wet audio");
    check(adapter->latencySamples() == stageDelay, "worker selection changed A2 latency");
    return mode;
  };
  check(run([](std::uint64_t) noexcept { return false; }) == A2WorkerMode::sdk_fallback,
        "refused time constraint did not select the SDK worker");
#if defined(__APPLE__)
  check(run(A2Worker::setTimeConstraint) == A2WorkerMode::realtime, "time constraint was not granted");
#endif
  std::cout << "a2_worker_selection=2 simulated_refusal=1\n";
}

#if defined(__APPLE__)
// Our worker beside real 44.1 kHz callbacks, with none, one or two blocks each.
void workerAtHostRate(const Bytes& bytes, const Json& tier, unsigned frames) {
  constexpr unsigned rate = 44100;
  ChainRate chain;
  chain.prepare(rate, static_cast<int>(frames));
  RateSchedule schedule{rate, frames};
  GpuRigProtection protection;
  HostCell cell(bytes, rate, frames, A2Worker::setTimeConstraint);
  DelayedReference reference(tier);
  std::array<unsigned, 3> mix{};
  for (unsigned i = 0; i < 300; ++i) {
    const auto before = cell.trace.blocks;
    runHostCallback(cell, chain, schedule, frames, protection, true, false, &reference);
    ++mix.at(cell.trace.blocks - before);
  }
  check(cell.adapter->a2WorkerMode() == A2WorkerMode::realtime && NamStageTestAccess::ownWorkerRuns(*cell.adapter) &&
            reference.peak > 1.e-6f && !protection.dropouts.load(),
        "the A2 worker changed a resampled stream");
  check(frames == 128 ? mix[2] > 20 && !mix[0] : mix[0] > 100 && !mix[2], "the 44.1 kHz callback mix was not exercised");
  std::cout << "a2_worker_rate=44100 frames=" << frames << " callbacks_with_0_1_2_blocks=" << mix[0] << '/'
            << mix[1] << '/' << mix[2] << '\n';
}

// The worker must stay out of the transport from the start of an offline
// render until a realtime block has run.
void workerYields(const Bytes& bytes) {
  HostCell cell(bytes, modelRate, q, A2Worker::setTimeConstraint);
  GpuRigProtection protection;
  auto& node = *cell.adapter;
  check(NamStageTestAccess::workerStep(node), "a realtime worker step was refused");
  std::atomic<bool> yielded{false};
  auto turn = NamStageTestAccess::holdWorkerTurn(node);
  std::thread offline([&] {
    NamStageTestAccess::yieldWorker(node);
    yielded = true;
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  const bool waited = !yielded;
  turn.unlock();
  offline.join();
  check(waited, "an offline render did not wait for the worker step in progress");
  check(!NamStageTestAccess::workerStep(node) && !NamStageTestAccess::workerStep(node),
        "the worker entered an offline render");
  Audio input{}, output{};
  node.processBlock(input.data(), output.data(), q, protection, {900'000'000ULL, 2'666'666, 0, 1});
  check(NamStageTestAccess::workerStep(node), "the worker did not return after a realtime block");
}
#endif

// Stop a live stage while its schedule still supplies valid deadlines, then
// check that none of them reaches the transport. An offline render must drive
// the shadow synchronously, because it can outrun the shadow worker.
// The A2 worker must leave the transport alone for exactly those blocks.
void stopWithHealthySchedule(const Bytes& bytes, const Json& tier, unsigned offlineBlocks,
                             A2Worker::Policy worker = nullptr) {
  HostCell cell(bytes, modelRate, q, worker);
  GpuRigProtection protection;
  DelayedReference reference(tier);
  reference.tolerance = 1.7e-5f;  // -95 dBFS
  constexpr unsigned live = 12;
  if (worker && cell.adapter->a2WorkerMode() == A2WorkerMode::sdk_fallback) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
    while (!NamStageTestAccess::sdkWorkerRuns(*cell.adapter) && std::chrono::steady_clock::now() < until)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  for (unsigned block = 0; block < live + callbacksPastWarming; ++block) {
    const auto stamp = 900'000'000ULL + block * 3'000'000ULL;
    const bool stopped = block >= live;
    const bool offline = stopped && block - live < offlineBlocks;
    if (worker && block == live && !offline)
      cell.host.beginCallback(*cell.adapter, stamp, q, true, false);
    else
      cell.beginCallback(stamp, q, !offline);
    if (block == live && !offline && !worker) NamStageTestAccess::simulatePriorActivation(*cell.adapter);
    std::array<float, q> samples{};
    for (unsigned i = 0; i < q; ++i) samples[i] = signal(block * q + i, 0);
    if (worker && block == live) {
      // Hold the real worker turn. A live stop must finish before we release
      // it, whereas an offline render must wait for exclusive access. The
      // observer handshake proves that the render reached the shadow hook,
      // rather than merely timing a thread that had not entered the adapter.
      std::atomic<bool> offlineEntered{false}, done{false};
      cell.trace.offlineEntered = &offlineEntered;
      auto turn = NamStageTestAccess::holdWorkerTurn(*cell.adapter);
      std::exception_ptr failure;
      std::thread render([&] {
        try {
          runStage(cell, samples, q, stamp, protection, stopped, &reference);
        } catch (...) {
          failure = std::current_exception();
        }
        done = true;
      });
      const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
      while (!done && !offlineEntered.load(std::memory_order_acquire) &&
             std::chrono::steady_clock::now() < limit)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      // The hook is immediately before yieldWorker(). Only start checking
      // exclusion once the offline callback has actually reached it.
      const bool entered = offlineEntered.load(std::memory_order_acquire);
      if (offline && entered) std::this_thread::sleep_for(std::chrono::milliseconds(20));
      const bool completedWhileHeld = done;
      turn.unlock();
      render.join();
      cell.trace.offlineEntered = nullptr;
      if (failure) std::rethrow_exception(failure);
      if (offline)
        check(entered && !completedWhileHeld, "an offline render did not wait for an active worker step");
      else
        check(!entered && completedWhileHeld, "a live stop waited on the A2 worker");
    } else {
      runStage(cell, samples, q, stamp, protection, stopped, &reference);
    }
    if (worker) {
      // After the warming period nothing uses the transport, so it stays as it was.
      const bool lastOffline = stopped && std::min(block - live, 49u) < offlineBlocks;
      const auto mode = cell.adapter->a2WorkerMode();
      const bool ownsWorker = mode == A2WorkerMode::realtime;
      check(NamStageTestAccess::ownWorkerRuns(*cell.adapter) == ownsWorker &&
                NamStageTestAccess::sdkWorkerRuns(*cell.adapter) == (mode == A2WorkerMode::sdk_fallback) &&
                (!ownsWorker || NamStageTestAccess::workerStep(*cell.adapter) != lastOffline),
            "the A2 worker entered an offline render or lost its selected worker mode");
    }
    const auto status = cell.adapter->transportStatus();
    const auto verdict = validate_gpu_audio_status(status);
    if (!verdict.accepted()) std::cerr << "block " << block << " error " << static_cast<int>(verdict.error) << '\n';
    check(verdict.accepted(), "the SDK rejects a stopped stage's status");
    check(block <= live || status.shadow_delivered_blocks != 0, "the status check saw no shadow counts");
  }
  check(cell.trace.blocks == live && cell.trace.shadowBlocks == 50 && !cell.trace.timedAfterStop &&
            cell.trace.offlineBlocks == std::min(offlineBlocks, 50u) &&
            cell.reserveAfterStop(protection, 0) && reference.peak > 1.e-6f,
        "a stopped live stage offered the GPU more work or left the shadow early");
}

// A shadow that lost an input has no full history. A stop must not play it,
// also in an offline render, which the SDK leaves out of its delivery counts.
constexpr unsigned recoveryBlocks = NamStageTestAccess::historyBlocks;
constexpr unsigned exactAgain = recoveryBlocks + stageDelay / q + 1;
void stopWithLostShadowInput(const Bytes& bytes, const Json& tier, bool offline) {
  constexpr unsigned live = 70;
  for (const unsigned age : {0u, 20u, exactAgain - 1, exactAgain}) {
    HostCell cell(bytes, modelRate, q);
    GpuRigProtection protection;
    DelayedReference reference(tier);
    reference.tolerance = 1.7e-5f;
    for (unsigned block = 0; block <= live; ++block) {
      const auto stamp = 900'000'000ULL + block * 3'000'000ULL;
      const bool stopped = block == live;
      cell.beginCallback(stamp, q, !(stopped && offline));
      if (stopped && !offline) NamStageTestAccess::simulatePriorActivation(*cell.adapter);
      if (block == live - age) NamStageTestAccess::loseShadowInput(*cell.adapter);
      if (stopped) {
        std::array<NAM_SAMPLE, q> input{}, output{};
        for (unsigned i = 0; i < q; ++i) input[i] = signal(block * q + i, 0);
        cell.adapter->processBlock(input.data(), output.data(), q, protection, cell.timing(q, q));
        reference.compare(input.data(), output.data(), q);
      } else {
        NamStageTestAccess::nextFromGpu(*cell.adapter);
        std::array<float, q> samples{};
        for (unsigned i = 0; i < q; ++i) samples[i] = signal(block * q + i, 0);
        runStage(cell, samples, q, stamp, protection, false, &reference);
      }
    }
    const bool stale = age < exactAgain;
    check(cell.trace.offlineBlocks == offline && cell.trace.shadowBlocks == 1 &&
              protection.dropouts.load() == stale &&
              NamStageTestAccess::renderingReserve(*cell.adapter) == stale,
          stale ? "a stop played a shadow without its history" : "a stop refused a shadow that was exact again");
  }
}

// The fixture uses an uninterrupted sine. Render that same input independently
// from the start and from the first reserve block. A full-history reference alone
// cannot check the intentionally different signal during the two fades.
struct RecoveryReference {
  enum class Source { full, fadeIn, reserve, fadeOut };

  explicit RecoveryReference(const Json& tier) : full(nam::get_dsp(tier)), reserve(nam::get_dsp(tier)) {
    full->ResetAndPrewarm(modelRate, q);
    reserve->ResetAndPrewarm(modelRate, q);
  }

  bool compare(const Audio& output, unsigned block, unsigned stop, Source source) {
    Audio due{}, wet{}, cold{};
    if (block * q >= stageDelay) {
      for (unsigned i = 0; i < q; ++i) due[i] = signal(block * q + i - stageDelay, 0);
      wet = render(*full, due);
      if (block > stop) cold = render(*reserve, due);
    }
    const float start = last;
    bool differs = false;
    for (unsigned i = 0; i < q; ++i) {
      const float t = static_cast<float>(i) / (q - 1);
      const float fade = t * t * (3.f - 2.f * t);
      const auto a = static_cast<float>(wet[i]), b = static_cast<float>(cold[i]);
      switch (source) {
        case Source::full: last = a; break;
        case Source::fadeIn: last = std::lerp(start, b, fade); break;
        case Source::reserve: last = b; break;
        case Source::fadeOut: last = std::lerp(b, a, fade); break;
      }
      check(std::abs(output[i] - last) <= 1.7e-5f, "recovery audio differed from the expected DSP or fade");
      differs |= std::abs(last - a) > 1.7e-5f;
    }
    return differs;
  }

  std::unique_ptr<nam::DSP> full, reserve;
  float last{};
};

// One late GPU block at every point of the shadow's recovery, with no stop.
// Without its history the shadow is a miss, and the reserve bridges it. An A1
// stage then plays its GPU again until the reserve is exact. An A2 stage has no
// GPU left after a miss, only that shadow. Unless the next block completes its
// history, the stage stays on the reserve. The A2 worker keeps its transport
// after a bridged block and leaves it alone while the host renders offline.
void missWithLostShadowInput(const Bytes& bytes, const Json& tier, bool a1,
                             A2Worker::Policy worker = nullptr) {
  using Source = RecoveryReference::Source;
  constexpr unsigned miss = 70;
  unsigned bridged = 0;
  for (unsigned age = 0; age <= exactAgain; ++age) {
    HostCell cell(bytes, modelRate, q, worker);
    if (a1) NamStageTestAccess::asA1(*cell.adapter, recoveryBlocks);
    GpuRigProtection protection;
    RecoveryReference reference(tier);
    const bool stale = age < exactAgain;
    // The late block is heard one block after it was due from the transport.
    const bool stays = stale && !a1 && age + 1 < exactAgain;
    for (unsigned block = 0; block < miss + recoveryBlocks + 10; ++block) {
      if (block == miss - age) NamStageTestAccess::loseShadowInput(*cell.adapter);
      if (block != miss && (a1 || !stale || block < miss)) NamStageTestAccess::nextFromGpu(*cell.adapter);
      const auto stamp = 900'000'000ULL + block * 3'000'000ULL;
      const bool offline = worker && stale && !stays && block >= miss + 5 && block < miss + 15;
      cell.beginCallback(stamp, q, !offline);
      Audio input{}, output{};
      for (unsigned i = 0; i < q; ++i) input[i] = signal(block * q + i, 0);
      cell.adapter->processBlock(input.data(), output.data(), q, protection, cell.timing(q, q));
      if (worker)
        check(NamStageTestAccess::workerStep(*cell.adapter) != offline &&
                  NamStageTestAccess::ownWorkerRuns(*cell.adapter),
              "the A2 worker left a bridged stage or entered its offline render");
      auto source = Source::full;
      if (stale && block == miss + 1) source = Source::fadeIn;
      else if (stays && block > miss + 1 && block <= miss + recoveryBlocks) source = Source::reserve;
      else if (stale && block == miss + 2) source = Source::fadeOut;
      reference.compare(output, block, miss, source);
      const bool reserve = stale && block >= miss + (stays ? 1 : recoveryBlocks);
      check(protection.dropouts.load() == (stale && block >= miss) &&
                NamStageTestAccess::renderingReserve(*cell.adapter) == reserve,
            stale ? "a late GPU block was replaced by a shadow without its history"
                  : "a late GPU block stopped a stage whose shadow was exact");
    }
    bridged += stale && !stays;
    check(!worker || cell.trace.offlineBlocks == (stale && !stays ? 10u : 0u), "wrong offline part after a bridge");
  }
  check(bridged != 0, "no stage returned to its transport after a bridge");
}

// An A1 stage that is still warming plays its GPU. A late block there, with a
// shadow without its history, starts another wrong stretch on the reserve. It
// is one more dropout, for all its blocks, whatever the count was before.
void lateAgainWhileWarming(const Bytes& bytes, const Json& tier, bool sibling, unsigned later) {
  using Source = RecoveryReference::Source;
  constexpr unsigned lost = 60, stop = 62;
  HostCell cell(bytes, modelRate, q);
  NamStageTestAccess::asA1(*cell.adapter, recoveryBlocks);
  GpuRigProtection protection;
  RecoveryReference reference(tier);
  const unsigned before = sibling ? 2 : 1;
  const unsigned late = stop + later;
  unsigned wrongBlocks = 0;
  for (unsigned block = 0; block < stop + recoveryBlocks + 70; ++block) {
    if (block == lost) NamStageTestAccess::loseShadowInput(*cell.adapter);
    // The rig stops for two blocks missed elsewhere, or for this stage's own.
    if (block == stop && sibling) protection.dropouts.store(before);
    if (block != late && (sibling || block != stop)) NamStageTestAccess::nextFromGpu(*cell.adapter);
    Audio input{}, output{};
    for (unsigned i = 0; i < q; ++i) input[i] = signal(block * q + i, 0);
    cell.adapter->processBlock(input.data(), output.data(), q, protection);
    const bool onReserve = block > late && block <= stop + recoveryBlocks;
    auto source = Source::full;
    if ((!sibling && block == stop + 1) || block == late + 1) source = Source::fadeIn;
    else if (!sibling && block == stop + 2) source = Source::fadeOut;
    else if (onReserve) source = Source::reserve;
    const bool differs = reference.compare(output, block, stop, source);
    wrongBlocks += onReserve && differs;
    const unsigned expected = block < stop ? 0 : before + (block >= late);
    check(protection.dropouts.load() == expected, "a second wrong stretch was not counted once");
    check(NamStageTestAccess::renderingReserve(*cell.adapter) == (block >= late),
          "a warming stage played a shadow without its history");
  }
  check(wrongBlocks > 1, "the second stretch was not longer than one block");
}

// A dropout elsewhere in the rig must not change what an A1 stage plays.
void siblingStopsA1(const Bytes& bytes, const Json& tier) {
  HostCell cell(bytes, modelRate, q);
  NamStageTestAccess::asA1(*cell.adapter, recoveryBlocks);
  GpuRigProtection protection;
  DelayedReference reference(tier);
  reference.tolerance = 1.7e-5f;  // -95 dBFS
  constexpr unsigned live = 60;
  for (unsigned block = 0; block < live + callbacksPastWarming; ++block) {
    if (block == live) protection.dropouts.store(1);
    Audio in{}, out{};
    for (unsigned i = 0; i < q; ++i) in[i] = signal(block * q + i, 0);
    cell.adapter->processBlock(in.data(), out.data(), q, protection);
    reference.compare(in.data(), out.data(), q);
    check(NamStageTestAccess::renderingReserve(*cell.adapter) == (block >= live + recoveryBlocks),
          "an A1 stage left its transport before the reserve had its history");
  }
  check(reference.peak > 1.e-6f && protection.dropouts.load() == 1 &&
            protection.protectedCpuBlocks.load() == callbacksPastWarming - recoveryBlocks - 1,
        "wrong A1 status after a dropout elsewhere");
  NamStageTestAccess::checkMissCount(*cell.adapter);
}

// Both model families have no feedback. Once a full history of clean input has
// passed, nothing of an earlier NaN may be left in a reserve.
void poisonClears(nam::DSP& poisoned, nam::DSP& clean, unsigned history) {
  Audio in{};
  in.fill(std::numeric_limits<NAM_SAMPLE>::quiet_NaN());
  const auto bad = render(poisoned, in);
  check(!std::isfinite(bad[q - 1]), "the reserve fixture was not poisoned");
  for (unsigned i = 0; i < q; ++i) in[i] = 0;
  render(clean, in);
  bool lasted = false;
  for (unsigned block = 0; block < history + 10; ++block) {
    for (unsigned i = 0; i < q; ++i) in[i] = signal(block * q + i, 0);
    const auto a = render(poisoned, in), b = render(clean, in);
    lasted |= !block && !std::isfinite(a[0]);
    if (block >= history) check(a == b, "a poisoned reserve kept its fault after a full history");
  }
  check(lasted, "the reserve forgot the fault at once");
}

// The history an A1 model needs follows its layers. One block less must show.
void a1History() {
  Json layer = {{"input_size", 1}, {"condition_size", 1}, {"channels", 2}, {"kernel_size", 3},
                {"head_size", 1}, {"head_bias", false}, {"activation", "Tanh"}, {"gated", false},
                {"dilations", {1, 64, 512, 130}}};
  auto second = layer;
  second["dilations"] = {2, 300};
  second["head_bias"] = true;
  second["head_size"] = 1;
  layer["head_size"] = 2;
  second["input_size"] = 2;
  Json model = {{"version", "0.5.4"}, {"architecture", "WaveNet"}, {"sample_rate", 48000},
                {"config", {{"layers", {layer, second}}, {"head", nullptr}, {"head_scale", 1.0}}}};
  Json weights = Json::array();
  Bytes bytes;
  // The SDK checks the weight count, so grow the list until it accepts.
  std::uint32_t seed = 1;
  do {
    seed = seed * 1664525u + 1013904223u;
    weights.push_back(0.9f * (static_cast<float>(seed >> 8) / 8388608.0f - 1.0f));
    model["weights"] = weights;
    model["weights"].push_back(1.0f);
    const auto text = model.dump();
    bytes.assign(text.begin(), text.end());
    check(weights.size() < 1000, "no weight count was accepted");
  } while (describeGpuModel(bytes).eligibility != GpuEligibility::Eligible);
  // 2 * (1 + 64 + 512 + 130 + 2 + 300) = 2018 samples.
  const auto blocks = NamStageTestAccess::warmBlocks(bytes);
  check(blocks == 16 && NamStageTestAccess::warmBlocks(1, {1}) == 1, "wrong A1 history length");
  const auto error = [&](unsigned warm) {
    auto full = nam::get_dsp(model), cold = nam::get_dsp(model);
    full->ResetAndPrewarm(modelRate, q);
    cold->ResetAndPrewarm(modelRate, q);
    constexpr unsigned start = 40;
    float worst = 0;
    for (unsigned block = 0; block <= start + warm; ++block) {
      Audio in{};
      for (unsigned i = 0; i < q; ++i) in[i] = signal(block * q + i, 0);
      const auto a = render(*full, in);
      if (block < start) continue;
      const auto b = render(*cold, in);
      if (block == start + warm)
        for (unsigned i = 0; i < q; ++i) worst = std::max(worst, static_cast<float>(std::abs(a[i] - b[i])));
    }
    return worst;
  };
  auto poisoned = nam::get_dsp(model), clean = nam::get_dsp(model);
  poisoned->ResetAndPrewarm(modelRate, q);
  clean->ResetAndPrewarm(modelRate, q);
  poisonClears(*poisoned, *clean, static_cast<unsigned>(blocks));
  const auto enough = error(static_cast<unsigned>(blocks)), less = error(static_cast<unsigned>(blocks) - 1);
  std::cout << "a1_history_blocks=" << blocks << " error=" << enough << " one_block_less=" << less << '\n';
  check(enough < 1.e-7f && less > 1.e-6f, "the A1 history length does not match the model");
}

// A stopped stage must not report a CPU provider that still names a GPU epoch.
void stoppedStatus() {
  GpuAudioStatus live{};
  live.selected_engine = GpuAudioEngine::Gpu;
  live.provider = GpuAudioProvider::Metal;
  live.provider_state = GpuAudioProviderState::Ready;
  live.sample_rate = modelRate;
  live.block_size = q;
  live.epoch = 7;
  live.delivery_epoch_active = true;
  live.gpu_kernel_available = true;
  check(validate_gpu_audio_status(live).accepted(), "invalid live status control");
  for (const auto state : {GpuAudioProviderState::Ready, GpuAudioProviderState::Degraded,
                           GpuAudioProviderState::Unavailable}) {
    auto stopped = live;
    stopped.provider_state = state;
    GpuNam::reportCpu(stopped);
    check(validate_gpu_audio_status(stopped).accepted(),
          "a stopped stage reported a status that the SDK rejects");
    // The transport's health read can lose to its writer. The node still
    // owns the actual shadow and the lifetime counts in that case.
    GpuAudioStatus node{};
    node.shadow_mode = GpuAudioShadowMode::Worker;
    node.shadow_late_blocks = 2;
    node.shadow_double_miss_blocks = 1;
    node.shadow_delivered_blocks = 19;
    stopped.shadow_delivered_blocks = 7;
    check(validate_gpu_audio_status(stopped).error == GpuAudioStatusError::ShadowCountsWithoutShadow,
          "missing shadow-mode control did not reproduce the invalid snapshot");
    GpuNam::reportShadow(stopped, node, 7);
    check(validate_gpu_audio_status(stopped).accepted() &&
          stopped.shadow_mode == GpuAudioShadowMode::Worker && stopped.shadow_late_blocks == 2 &&
          stopped.shadow_double_miss_blocks == 1 && stopped.shadow_delivered_blocks == 7 &&
          stopped.fallback_blocks == 7 && stopped.provider == GpuAudioProvider::Cpu &&
          !stopped.delivery_epoch_active, "incoherent shadow status after a missed mirror read");
  }
}

// The full text names the worker of every A2 stage, also after a dropout.
void workerText() {
  // tools/release/test_verify_live_host_receipt.py reads this line from here and
  // checks that a live A2 cell with it qualifies. Keep the literal on one line.
  constexpr std::string_view a2LiveStatusLine = "GPU audio · GPU blocks 40 · Fallback 0 · A2 workers realtime 1 · SDK fallback 0 · +768 samples";
  Processor::GpuStatus live{};
  live.requested = true;
  live.gpuStages = live.activeGpuStages = live.a2RealtimeWorkers = 1;
  live.gpuBlocks = 40;
  live.latencySamples = 768;
  check(describeGpuStatus(live) == a2LiveStatusLine, "the live A2 status line changed");
  Processor::GpuStatus status{};
  status.requested = true;
  status.gpuStages = 3;
  for (const unsigned dropouts : {0u, 1u}) {
    status.dropoutBlocks = dropouts;
    status.a2RealtimeWorkers = status.a2FallbackWorkers = 0;
    const auto summary = describeGpuStatus(status, GpuStatusDetail::Summary);
    check(describeGpuStatus(status).find("A2 workers") == std::string::npos, "status text invented an A2 worker");
    status.a2RealtimeWorkers = 2;
    status.a2FallbackWorkers = 1;
    check(describeGpuStatus(status).find("A2 workers realtime 2 · SDK fallback 1") != std::string::npos,
          "status text lost the A2 worker modes");
    check(describeGpuStatus(status, GpuStatusDetail::Summary) == summary, "summary text changed with the A2 worker");
  }
}

// render-model writes this record on every path. A stage's mode reaches it from
// the prepared stage, for one or several instances, and stays after a dropout.
void workerRecords() {
  std::ostringstream out;
  writeA2Worker(out, 0, {});
  check(out.str().empty(), "a rig without A2 wrote a worker record");
  std::string expected;
  const std::pair<A2WorkerMode, const char*> cases[]{{A2WorkerMode::none, " realtime=0 sdk_fallback=0\n"},
      {A2WorkerMode::realtime, " realtime=1 sdk_fallback=0\n"},
      {A2WorkerMode::sdk_fallback, " realtime=0 sdk_fallback=1\n"}};
  std::size_t index = 0;
  for (const auto& [mode, counts] : cases)
    for (const auto kind : {A2Model::Kind::Lite, A2Model::Kind::Full})
      for (const unsigned dropouts : {0u, 1u}) {
        a2::StageStatus stage{};
        stage.tier = a2::SelectedTier{kind, 0};
        stage.worker = mode;
        Processor::GpuStatus status{};
        status.noteA2(stage, 0);
        status.dropoutBlocks = dropouts;
        writeA2Worker(out, index, status);
        expected += "a2_worker index=" + std::to_string(index++) +
                    " lead_blocks=" + std::to_string(a2::providerConfig.lead) + counts;
      }
  check(out.str() == expected, "wrong A2 worker records");
}

void earlyCallbackTelemetry(const Bytes& bytes) {
  constexpr unsigned frames = 32;
  constexpr auto steady = 1'000'000'000ULL * frames / modelRate;
  constexpr auto dispatch = 1'000'000'000ULL * q / modelRate;
  constexpr auto first = 900'000'000ULL;
  HostCell cell(bytes, modelRate, frames);
  const auto snapshot = [&] { return cell.host.status(cell.adapter.get()); };
  const auto initial = snapshot();
  GpuRigProtection protection;
  std::array<float, frames> samples{};
  const auto renderSlice = [&](std::uint64_t stamp, bool stopped) {
    runStage(cell, samples, frames, stamp, protection, stopped);
  };
  cell.beginCallback(first, frames, true);
  renderSlice(first, false);
  cell.beginCallback(first + steady, frames, true);
  renderSlice(first + steady, false);
  check(snapshot().reason == initial.reason && !snapshot().earlyCallback.required_ns,
        "exact outer gap stopped the adapter");

  // The third callback cannot complete a quantum. Inspect before any slice.
  const auto early = first + 2 * steady - 1;
  cell.beginCallback(early, frames, true);
  const auto empty = snapshot();
  check(!empty.providerActive && !empty.eligible && empty.reason == "early_callback" &&
            empty.earlyCallback.observed_ns == steady - 1 && empty.earlyCallback.required_ns == steady,
        "short empty callback lost its exact gap");
  renderSlice(early, true);
  cell.beginCallback(early + steady, frames, true);
  renderSlice(early + steady, true);
  check(!cell.trace.blocks && snapshot().earlyCallback.observed_ns == steady - 1,
        "later slices resumed submission or replaced the first short gap");

  a2::Host moved(std::move(cell.host));
  check(!snapshot().earlyCallback.required_ns && moved.status(cell.adapter.get()).tier &&
            moved.status(cell.adapter.get()).earlyCallback.required_ns == steady,
        "stage move lost or duplicated the short gap");
  cell.host = std::move(moved);
  check(snapshot().earlyCallback.observed_ns == steady - 1 &&
            !moved.status(nullptr).earlyCallback.required_ns, "stage assignment lost the stop");
  cell.adapter.reset();
  const auto refused = cell.host.prepare(modelRate, frames, 0, *cell.cpu, {}, a2::providerConfig, &cell.trace);
  const auto reset = snapshot();
  const auto expected = fixtures::expectedA2Refusal(currentA2RecordId(A2CalibrationKind::Lite));
  check(!refused && reset.reason == expected && !reset.earlyCallback.observed_ns &&
            !reset.earlyCallback.required_ns, "new preparation inherited the prior gap");

  // At 48 kHz four floored 32-frame periods fall 2 ns short of the
  // dispatch bound. Reach it exactly once, then miss it by just 1 ns.
  HostCell due(bytes, modelRate, frames);
  auto stamp = first;
  for (unsigned i = 0; i < 12; ++i) {
    if (i == 7) stamp += dispatch - 4 * steady;
    if (i == 11) stamp += dispatch - 4 * steady - 1;
    due.beginCallback(stamp, frames, true);
    check(!due.host.status(due.adapter.get()).earlyCallback.required_ns,
          "valid outer gap failed before dispatch");
    runStage(due, samples, frames, stamp, protection, i == 11);
    stamp += steady;
  }
  const auto shortDispatch = due.host.status(due.adapter.get());
  check(due.trace.blocks == 2 && shortDispatch.reason == "early_callback" &&
            shortDispatch.earlyCallback.observed_ns == dispatch - 1 &&
            shortDispatch.earlyCallback.required_ns == dispatch,
        "dispatch did not accept equality and report the first short submission gap");
  due.adapter.reset();
  due.host.clear();
  check(!due.host.status(nullptr).earlyCallback.required_ns, "cleared host retained its stop");

  // A stale GPU selection and older deliveries must not revive either stage.
  Processor::GpuStatus status{.requested = true, .latencySamples = 2 * stageDelay};
  status.noteA2(initial, 0);
  status.noteA2(empty, 1);
  status.noteA2(shortDispatch, Processor::maxBlocks - 1);
  status.noteModel(GpuEligibility::Eligible, "GPU model preparation failed");
  for (const auto* stopped : {&empty, &shortDispatch})
    status.addGpuStage({.selected_engine = GpuAudioEngine::Gpu}, {.gpu_blocks = 1}, stopped);
  check(status.hasEarlyCallback() && !status.gpuActive() && !status.activeA2GpuStages &&
            status.fallbackStages == 2 && status.gpuBlocks == 2 &&
            !status.a2EarlyCallbacks[0].required_ns &&
            status.a2EarlyCallbacks[1].observed_ns == steady - 1 &&
            status.a2EarlyCallbacks[1].required_ns == steady &&
            status.a2EarlyCallbacks.back().observed_ns == dispatch - 1 &&
            status.a2EarlyCallbacks.back().required_ns == dispatch &&
            describeGpuStatus(status).find(empty.explanation.detail) != std::string::npos &&
            describeGpuStatus(status, GpuStatusDetail::Summary).find(empty.explanation.summary) != std::string::npos,
        "sibling or GPU history hid a stopped stage or mixed its timing values");
}

void delayedTwoPlusTwo(const Bytes& bytes) {
  struct ObservedPair {
    Trace trace;
    std::array<unsigned, 2> deltas{};
  };
  GpuA2HostSetup setup{};
  // Intentionally irregular negative control, so make no steady promise.
  setup.host_sample_rate = 44100;
  setup.host_block_size = 128;
  setup.min_callback_gap_ns = 128'000'000'000ULL / 44100;
  setup.max_blocks_per_callback = 2;
  setup.instances = 4;
  const auto run = [&](GpuAudioCallbackTiming first, GpuAudioCallbackTiming second) {
    ObservedPair observed;
    auto cpu = selected(bytes);
    auto adapter = NamStageTestAccess::cpuOnly(bytes, *cpu, observed.trace, setup);
    GpuRigProtection protection;
    std::array<NAM_SAMPLE, 2 * q> input{}, output{};
    adapter->processBlock(input.data(), output.data(), 2 * q, protection, first);
    observed.deltas[0] = observed.trace.blocks;
    adapter->processBlock(input.data(), output.data(), 2 * q, protection, second);
    observed.deltas[1] = observed.trace.blocks - observed.deltas[0];
    return observed;
  };

  // Two distinct double callbacks would each look locally legitimate,
  // yet this adjacent pair exceeds the 44.1 kHz two-callback bound.
  constexpr auto gap = 128'000'000'000ULL / 44100;
  constexpr auto next = 700'000'000ULL + gap;
  const auto adjacent = run({700'000'000, gap, 1, 2}, {next, gap, 1, 2});
  check(adjacent.deltas == std::array{2u, 2u}, "negative control did not submit two double callbacks");
  const auto& timing = adjacent.trace.timing;
  check(timing[0].callback_start_ns == 700'000'000 && timing[0].blocks_after == 1 &&
            timing[1].callback_start_ns == 700'000'000 && timing[1].blocks_after == 0 &&
            timing[2].callback_start_ns == next && timing[2].blocks_after == 1 &&
            timing[3].callback_start_ns == next && timing[3].blocks_after == 0,
        "adjacent delayed double callbacks lost distinct timestamps");

  SubmissionBound bound;
  check(bound.accept(44100, 128, adjacent.deltas[0]) && !bound.accept(44100, 128, adjacent.deltas[1]),
        "window checker accepted catch-up across distinct double callbacks");
  const auto repeated = run({700'000'000, gap, 1, 2}, {700'000'000, gap, 1, 2});
  check(repeated.trace.blocks == 4 && !repeated.trace.timing[2].callback_start_ns &&
            !repeated.trace.timing[3].callback_start_ns,
        "repeated timestamp revived a prior delayed deadline");
  std::cout << "delayed_callback_observer_deltas=" << adjacent.deltas[0] << '+' << adjacent.deltas[1]
            << " diagnostic_window_rejected=1 repeated_timestamp_deadline_refused=1\n";
}

#endif

void rateAdapterTiming(const Bytes& bytes, const Json& tier) {
  stoppedStageStatus();
  // Also exercise the independent bound when the SDK has no timed overload.
  SubmissionBound catchUp, held;
  check(catchUp.accept(44100, 128, 2) && !catchUp.accept(44100, 128, 2) &&
            held.accept(48000, 64, 0) && !held.accept(48000, 64, 0),
        "schedule oracle accepted an adjacent double or a held quantum");
#if T3K_HAS_A2_PROVIDER_API
  refusedAfterActivation(bytes, tier);
  workerSelection(bytes, tier);
#if defined(__APPLE__)
  workerAtHostRate(bytes, tier, 128);
  workerAtHostRate(bytes, tier, 64);
  workerYields(bytes);
#endif
  // A cold reserve must be audible, so use the model with a long history.
  const auto history = t3k::fixtures::a2HistoryBytes();
  const auto historyTier = Json::parse(history).at("config").at("submodels").front().at("model");
  stopWithHealthySchedule(history, historyTier, 0);
  for (const bool offline : {false, true}) stopWithLostShadowInput(history, historyTier, offline);
  for (const bool a1 : {false, true}) missWithLostShadowInput(history, historyTier, a1);
  for (const bool sibling : {false, true})
    for (const unsigned later : {2u, 9u}) lateAgainWhileWarming(history, historyTier, sibling, later);
  stoppedStatus();
  workerText();
  workerRecords();
  siblingStopsA1(history, historyTier);
  auto poisoned = nam::get_dsp(historyTier), clean = nam::get_dsp(historyTier);
  poisoned->ResetAndPrewarm(modelRate, q);
  clean->ResetAndPrewarm(modelRate, q);
  poisonClears(*poisoned, *clean, NamStageTestAccess::historyBlocks);
  a1History();
  constexpr unsigned throughout = 1000;
  stopWithHealthySchedule(history, historyTier, throughout);
#if defined(__APPLE__)
  for (const auto offlineBlocks : {0u, 10u, throughout})
    stopWithHealthySchedule(history, historyTier, offlineBlocks, A2Worker::setTimeConstraint);
  missWithLostShadowInput(history, historyTier, false, A2Worker::setTimeConstraint);
#endif
  // Exercise the SDK-owned worker when the real-time policy is denied. The
  // same bounded shadow handshake and delayed-audio oracle must still hold.
  stopWithHealthySchedule(history, historyTier, 10,
                         [](std::uint64_t) noexcept { return false; });
  earlyCallbackTelemetry(bytes);
  delayedTwoPlusTwo(bytes);
#endif
  unsigned cells = 0;
  for (const auto rate : {44100u, 48000u, 96000u}) {
    for (const auto frames : {32u, 64u, 128u}) {
      rateCell(bytes, rate, frames);
      coincidentDeadlines(bytes, tier, rate, frames);
      ++cells;
    }
  }
  stoppedHostCallback(bytes, tier, 16, true, 0);
  stoppedHostCallback(bytes, tier, 127, true, 1);
  stoppedHostCallback(bytes, tier, 321, true, 3);
  stoppedHostCallback(bytes, tier, 128, false, 1);
  serialHostTiming(bytes, tier);
  trimmedSerialStartup(bytes, tier, 32);
  trimmedSerialStartup(bytes, tier, 64);
  std::cout << "rate_adapter_cells=" << cells << " cpu_only_host_timing=1\n";
}
} // namespace

int main() try {
  const auto bytes = t3k::fixtures::a2SignalBytes();
  const auto document = Json::parse(bytes);
#if T3K_HAS_A2_PROVIDER_API
  refusedAtCreation(bytes, document);
#endif
  rateAdapterTiming(bytes, document.at("config").at("submodels").front().at("model"));
  checkA2ProductionPath();
#if T3K_HAS_A2_PROVIDER_API
  idleClassification();
  std::cout << "PASS CPU-only adapter and timed transport observer. No GPU admission.\n";
#else
  std::cout << "PASS CPU reserve and callback schedule. Timed A2 transport disabled in this build.\n";
#endif
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
