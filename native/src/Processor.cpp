#include "Processor.hpp"
#include "A2CaptureExport.hpp"
#include "A2ModelIdentity.hpp"
#if defined(T3K_HAS_A2_MEASURED_TIMING_APPROVALS)
#include T3K_A2_MEASURED_TIMING_HEADER
#endif
#include <pulp/gpu_audio/gpu_audio_availability.hpp>

#include <pulp/state/properties_file.hpp>
#include "ArtworkUrl.hpp"

#include <pulp/audio/audio_file.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <new>
#include <thread>
#include <type_traits>
#if defined(_WIN32)
#include <process.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace t3k {
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
void armCaptureAllocationFailureForTest(int phase) noexcept;
#endif
namespace {

#if defined(T3K_HAS_A2_MEASURED_TIMING_APPROVALS)
// This live core translation unit anchors the generated section in every
// format image, including links that use dead stripping.
[[gnu::used]] const volatile void* const a2TimingLinkAnchor =
    &t3k::a2::a2TimingLinkedTable;
#endif

bool supportsGpuHostRate(double rate) noexcept {
  return rate == 44100.0 || rate == ChainRate::baseRate || rate == 96000.0;
}

#if !defined(_WIN32)
class CaptureFd {
public:
  explicit CaptureFd(int fd = -1) noexcept : fd_(fd) {}
  ~CaptureFd() { if (fd_ >= 0) ::close(fd_); }
  CaptureFd(const CaptureFd&) = delete;
  CaptureFd& operator=(const CaptureFd&) = delete;
  CaptureFd(CaptureFd&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
  CaptureFd& operator=(CaptureFd&& other) noexcept {
    if (this != &other) {
      if (fd_ >= 0) ::close(fd_);
      fd_ = std::exchange(other.fd_, -1);
    }
    return *this;
  }
  int get() const noexcept { return fd_; }
  int release() noexcept { return std::exchange(fd_, -1); }
private:
  int fd_;
};

int openCaptureDirectory(const std::filesystem::path& directory) {
  if (!directory.is_absolute()) return -1;
  CaptureFd current(::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  if (current.get() < 0) return -1;
  for (const auto& component : directory.relative_path()) {
    const auto name = component.string();
    if (name.empty() || name == "." || name == "..") return -1;
    CaptureFd next(::openat(current.get(), name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (next.get() < 0) return -1;
    current = std::move(next);
  }
  struct stat status {};
  if (::fstat(current.get(), &status) != 0 || !S_ISDIR(status.st_mode) ||
      status.st_uid != ::geteuid() || (status.st_mode & 0022) != 0) return -1;
  return current.release();
}

bool writeCaptureBytes(int fd, const std::string& bytes) noexcept {
  std::size_t offset = 0;
  while (offset < bytes.size()) {
    const auto count = ::write(fd, bytes.data() + offset, bytes.size() - offset);
    if (count < 0 && errno == EINTR) continue;
    if (count <= 0) return false;
    offset += static_cast<std::size_t>(count);
  }
  return true;
}
#endif

constexpr std::array<uint8_t, 4> blockNamesTag{'T', '3', 'N', '1'};
constexpr std::array<uint8_t, 4> blockArtworkTag{'T', '3', 'N', '2'};
constexpr std::array<uint8_t, 4> blockCatalogTag{'T', '3', 'N', '3'};
constexpr std::array<uint8_t, 4> blockGearTag{'T', '3', 'N', '4'};
constexpr std::array<uint8_t, 4> blockModelTallyTag{'T', '3', 'N', '5'};
constexpr std::size_t blockNameLimit = 512;
constexpr auto namesOverhead = blockNamesTag.size() + sizeof(uint32_t) +
    Processor::maxBlocks * (8 * sizeof(uint32_t) + 3 * blockNameLimit + artworkUrlLimit);
constexpr std::array<uint8_t, 4> gpuStateTag{'T', '3', 'G', '1'};
constexpr std::array<uint8_t, 4> cpuStateTag{'T', '3', 'G', '0'};
constexpr std::array<uint8_t, 4> stateTag{'T', '3', 'R', '1'};
constexpr std::array<uint8_t, 4> oldChainTag{'T', '3', 'R', '2'};
constexpr std::array<uint8_t, 4> trimChainTag{'T', '3', 'R', '3'};
constexpr std::array<uint8_t, 4> chainTag{'T', '3', 'R', '4'};
constexpr std::array<uint8_t, 4> bypassChainTag{'T', '3', 'R', '5'};
constexpr std::array<uint8_t, 4> irRoutingChainTag{'T', '3', 'R', '6'};
constexpr uint32_t normalizeModelFlag = 1;
constexpr uint32_t bypassBlockFlag = 2;
constexpr uint32_t monoIrFlag = 4;
constexpr std::array<uint8_t, 4> oldPresetTag{'T', '3', 'P', '1'};
constexpr std::array<uint8_t, 4> gatePresetTag{'T', '3', 'P', '2'};
constexpr std::array<uint8_t, 4> loudnessPresetTag{'T', '3', 'P', '3'};
constexpr std::array<uint8_t, 4> tonePresetTag{'T', '3', 'P', '4'};
constexpr std::array<uint8_t, 4> spreadPresetTag{'T', '3', 'P', '5'};
constexpr std::array<uint8_t, 4> imagePresetTag{'T', '3', 'P', '6'};
constexpr std::array<uint8_t, 4> presetTag{'T', '3', 'P', '7'};
constexpr std::size_t loudnessControlCount = 8;
constexpr std::size_t modelLimit = 64 * 1024 * 1024;
// Ten seconds of stereo float64 at the maximum accepted IR rate, plus headers.
constexpr std::size_t cabinetLimit = 64 * 1024 * 1024;
constexpr std::size_t rigLimit = modelLimit + cabinetLimit;
constexpr std::size_t blockOverhead = 1 + (7 + 6 * 4) * sizeof(uint32_t);
constexpr std::array<uint8_t, 4> eqChainTag{'T', '3', 'R', '7'};
constexpr std::array<uint8_t, 4> routedChainTag{'T', '3', 'R', '8'};

bool validBlockSettings(const BlockSettings& settings) {
  const auto normalized = [](float value) { return value >= 0.0f && value <= 1.0f; };
  return normalized(settings.input) && normalized(settings.output) && normalized(settings.modelSize) &&
      (settings.mix == -1.0f || normalized(settings.mix)) && settings.eq.valid();
}

// These controls change the signal around an existing model. Enabling a
// stage, routing an IR or selecting a different tier still needs preparation.
bool compatibleControlEdit(BlockSettings current, const BlockSettings& saved) {
  current.input = saved.input;
  current.output = saved.output;
  current.mix = saved.mix;
  current.normalizeModel = saved.normalizeModel;
  current.eq = saved.eq;
  return current == saved;
}

std::vector<uint8_t> readAsset(const std::filesystem::path& file, std::size_t limit) {
  std::ifstream input(file, std::ios::binary | std::ios::ate);
  const auto length = input.tellg();
  if (length <= 0 || static_cast<std::uintmax_t>(length) > limit)
    throw std::runtime_error("The selected file is unreadable, empty, or too large");
  std::vector<uint8_t> bytes(static_cast<std::size_t>(length));
  input.seekg(0);
  if (!input.read(reinterpret_cast<char*>(bytes.data()), length))
    throw std::runtime_error("Could not read the selected file");
  return bytes;
}

void appendU32(std::vector<uint8_t>& state, uint32_t value) {
  for (unsigned shift = 0; shift < 32; shift += 8)
    state.push_back(static_cast<uint8_t>(value >> shift));
}

void appendAsset(std::vector<uint8_t>& state, std::span<const uint8_t> bytes) {
  appendU32(state, static_cast<uint32_t>(bytes.size()));
  state.insert(state.end(), bytes.begin(), bytes.end());
}

uint32_t takeU32(std::span<const uint8_t>& state) {
  if (state.size() < 4) throw std::runtime_error("Truncated rig state");
  uint32_t value = 0;
  for (unsigned i = 0; i < 4; ++i)
    value |= static_cast<uint32_t>(state[i]) << (8 * i);
  state = state.subspan(4);
  return value;
}

std::span<const uint8_t> takeAsset(std::span<const uint8_t>& state, std::size_t limit) {
  const auto length = takeU32(state);
  if (length > limit || length > state.size()) throw std::runtime_error("Invalid rig asset length");
  const auto payload = state.first(length);
  state = state.subspan(length);
  return payload;
}

std::string cleanBlockName(std::string name) {
  if (name.size() > blockNameLimit) {
    auto length = blockNameLimit;
    while (length > 0 && (static_cast<unsigned char>(name[length]) & 0xc0) == 0x80)
      --length;
    name.resize(length);
  }
  for (auto& ch : name) {
    if (static_cast<unsigned char>(ch) < 32 || ch == 127) ch = ' ';
  }
  return name;
}

std::string takeBlockName(std::span<const uint8_t>& bytes) {
  const auto value = takeAsset(bytes, blockNameLimit);
  if (value.empty()) return {};
  return cleanBlockName(std::string(reinterpret_cast<const char*>(value.data()), value.size()));
}

void appendBlockName(std::vector<uint8_t>& bytes, const std::string& name) {
  appendAsset(bytes, {reinterpret_cast<const uint8_t*>(name.data()), name.size()});
}

std::string localBlockName(const std::filesystem::path& path) {
  const auto utf8 = path.stem().u8string();
  return {reinterpret_cast<const char*>(utf8.data()), utf8.size()};
}

template<typename Asset>
std::span<const uint8_t> bytesOf(const Asset* asset) {
  return asset ? std::span<const uint8_t>(*asset->bytes) : std::span<const uint8_t>{};
}

}  // namespace

void Processor::Rig::summarize() {
  nam = nullptr;
  cabinet = nullptr;
  stereoStartIr = nullptr;
  simple = route == 0;
  compact = route == 0;
  normalizeNam = false;
  tailHasNam = false;
  std::size_t payloadBytes = 0;
  if (blocks.size() > maxBlocks) throw std::runtime_error("The rig has too many blocks");
  for (auto& block : blocks) {
    if (!validBlockSettings(block.settings)) throw std::runtime_error("Invalid block gain or mix");
    block.inputGain = gain(block.settings.input);
    block.outputGain = gain(block.settings.output);
    simple = simple && block.settings == BlockSettings{};
    payloadBytes += std::visit([](const auto& asset) { return asset->bytes->size(); }, block.asset);
    if (auto model = std::get_if<ModelAsset>(&block.asset)) {
      tailHasNam |= block.lane == ChainLane::tail && block.settings.enabled;
      auto settings = block.settings;
      settings.modelSize = 0.0f;
      settings.normalizeModel = false;
      compact = compact && !nam && !cabinet && settings == BlockSettings{};
      nam = model->get();
      normalizeNam = block.settings.normalizeModel;
    } else {
      compact = compact && !cabinet && block.settings == BlockSettings{};
      cabinet = std::get<IrAsset>(block.asset).get();
    }
  }
  simple = simple && compact;
  if (payloadBytes > rigLimit) throw std::runtime_error("The rig exceeds the embedded asset size limit");

  // Only IRs after the last NAM can open the mono chain into stereo.
  // Record the first stereo IR in playback order.
  if (route && !(route & mergeRoute)) return;
  for (auto it = blocks.rbegin(); it != blocks.rend(); ++it) {
    if (route && it->lane != ChainLane::tail) continue;
    if (!it->settings.enabled) continue;
    const auto ir = std::get_if<IrAsset>(&it->asset);
    if (!ir) break;
    if (it->settings.stereoIr && (*ir)->stage.hasStereoKernel()) stereoStartIr = ir->get();
  }
}

void Processor::publishRig(std::unique_ptr<Rig> rig, RigChange change, std::optional<HistoryKey> key) {
  // A refused fifth A2 keeps playing on CPU with no delay. When an edit
  // releases a position, reserve it in the new rig before reporting latency.
  // The previous reader can still own both the outgoing lease and the
  // undelayed CPU model. Never prepare or modify either of those assets.
  std::bitset<maxBlocks> vacancies;
  if (observeHost_ && rigPrepared_ && rig->gpuRequested && !rig->route &&
      !gpuProtection_.dropouts.load(std::memory_order_relaxed)) {
    for (std::size_t i = 0; i < rig->blocks.size(); ++i) {
      auto& block = rig->blocks[i];
      if (!block.settings.enabled || block.a2Delay || block.a2Cells.hasCapacity ||
          !block.isA2() || !rig->hasA2Position(block)) continue;
      const auto& old = std::get<ModelAsset>(block.asset);
      auto replacement = std::make_shared<Asset<NamStage>>();
      replacement->bytes = old->bytes;
      replacement->identity = old->identity;
      replacement->stage.load(*replacement->bytes);
      Block reserved = block;
      reserved.asset = std::move(replacement);
      // Do not try a provider until the retired reader releases its lease.
      // An unconfirmed shape stays on the normal observation path.
      prepareBlock(*rig, reserved, true, nullptr, true);
      if (!reserved.a2Delay) {
        // None of the rows can run, or this edit began at the late limit.
        // Keep the playing CPU history and let the editor report the newly
        // probed reason instead of capacity.
        block.a2Cells = reserved.a2Cells;
        continue;
      }
      reserved.eq = block.eq;
      reserved.eqHistory = block.eqHistory;
      block = std::move(reserved);
      if (block.a2Cells.select(controlShape(), {}).eligible) vacancies.set(i);
    }
  }
  // A direct opt-in or multi-model edit can span a shape change or a
  // deadline stop. Discard only unpublished starts. A reused playing
  // node still owns its original schedule and stop latch.
  if (observeHost_ && rigPrepared_ && rig->gpuRequested && !rig->route) {
    accountA2LateStops();
    for (std::size_t i = 0; i < rig->blocks.size(); ++i) {
      auto& block = rig->blocks[i];
      if (!block.a2Observation || !block.a2Delay || !block.settings.enabled ||
          (block.a2Observation == controlShape() && !gpuProtection_.dropouts.load() &&
           a2LateStops_ < a2LateLimit) ||
          std::ranges::find(rig_->blocks, block.asset, &Block::asset) != rig_->blocks.end()) continue;
      // Discard only the unplayed provider. A tier edit must still
      // inherit the original live slot's delay and compatible EQ history.
      const Block* previous = change != RigChange::restore && i < rig_->blocks.size()
          ? &rig_->blocks[i] : nullptr;
      prepareBlock(*rig, block, true, previous, true);
    }
  }
  rig->summarize();
  rig->updateGpuDelay();
  // A timeout defers the one capacity retry. Follow the exact reserve
  // across moves, but never rearm a retry that already ran and failed.
  auto pending = vacancies;
  bool newPending = vacancies.any();
  for (std::size_t i = 0; i < rig->blocks.size(); ++i) {
    const auto& block = rig->blocks[i];
    if (!block.settings.enabled || !block.a2Delay ||
        std::get<ModelAsset>(block.asset)->stage.a2PreparationReason() != "stream_capacity") continue;
    const auto previous = std::ranges::find(rig_->blocks, block.asset, &Block::asset);
    if (previous == rig_->blocks.end()) {
      newPending = true;
      pending.set(i);
    } else if (deferredA2_[previous - rig_->blocks.begin()]) {
      pending.set(i);
    }
  }
  const bool releasing = rig_->hasA2Gpu && std::ranges::any_of(rig_->blocks, [&](const Block& block) {
    return block.settings.enabled && block.a2Delay && std::get<ModelAsset>(block.asset)->stage.a2Prepared() &&
           std::ranges::find(rig->blocks, block.asset, &Block::asset) == rig->blocks.end();
  });
  if (change == RigChange::edit || change == RigChange::routing || change == RigChange::preset) {
    const auto now = std::chrono::steady_clock::now();
    const bool coalescing = key && key == lastHistoryKey_ && !undo_.empty() && redo_.empty() &&
                            now - lastHistoryEdit_ <= std::chrono::milliseconds(1500);
    if (!coalescing) retainHistory(undo_, captureChain());
    redo_.clear();
    lastHistoryKey_ = key;
    lastHistoryEdit_ = now;
  } else if (change == RigChange::restore) {
    undo_.clear();
    redo_.clear();
    lastHistoryKey_.reset();
  } else if (change == RigChange::history) {
    lastHistoryKey_.reset();
  }
  const bool restored = change == RigChange::restore || change == RigChange::preset ||
                        change == RigChange::history || change == RigChange::routing;
  rig->restoreGeneration = rig_->restoreGeneration + restored;
  exchangeRig(std::move(rig));
  if (!rig_->route || change == RigChange::restore || change == RigChange::preset)
    for (auto& solo : laneSolo_) solo.store(false);
  branchedRouting_.store(rig_->route != 0, std::memory_order_relaxed);
  updateTail();
  updateLatency();
  // Carried retries alone must not add a wait to unrelated control edits.
  deferredA2_ = pending;
  if (reclaimRetired(releasing || newPending) && pending.any() &&
      retryA2(pending, controlShape())) deferredA2_.reset();
  scheduleA2Observation();
}

void Processor::exchangeRig(std::unique_ptr<Rig> rig) {
  retired_.push_back(std::move(rig_));
  rig_ = std::move(rig);
  rig_->captureGeneration = ++captureGeneration_;
  published_.store(rig_.get());
}

// Under rigMutex_. Charge the source on observation, even if its park
// loses publication or an edit replaces it without ever trying to park.
NamStage::IdleAction Processor::observeA2Stop(const Block& block) noexcept {
  if (!block.settings.enabled || !block.a2Delay) return NamStage::IdleAction::keep;
  auto& source = *std::get<ModelAsset>(block.asset);
  const auto action = source.stage.idleAction();
  if (action == NamStage::IdleAction::late && !std::exchange(source.a2LateCounted, true))
    ++a2LateStops_;
  return action;
}

// Under rigMutex_, once per edit and before it prepares anything. Every delay
// decision of the edit follows this answer, so a late block that arrives while
// the edit is prepared cannot change half of it. Only a provider start asks
// for the current count.
void Processor::beginA2Edit(Rig& rig) noexcept {
  accountA2LateStops();
  rig.a2AtLimit = a2LateStops_ >= a2LateLimit;
}

void Processor::accountA2LateStops() noexcept {
  if (!observeHost_ || a2LateStops_ >= a2LateLimit) return;
  const auto account = [this](const Rig& rig) {
    if (rig.hasA2Gpu)
      for (const auto& block : rig.blocks) observeA2Stop(block);
  };
  account(*rig_);
  for (const auto& rig : retired_) account(*rig);
}

bool Processor::reclaimRetired(bool wait) {
  if (retired_.empty()) return true;
  // RigRead increments before loading published_. After one zero following
  // exchangeRig, any new reader can only see the replacement. No callback
  // notification, mutex or ownership work is needed.
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(20);
  while (readers_.load() != 0) {
    if (!wait || std::chrono::steady_clock::now() >= deadline) return false;
    std::this_thread::sleep_for(std::chrono::microseconds(100));
  }
  // The last reader or a completion still in flight can report a late block
  // after the edit began. Join the workers that only retired rigs own before
  // the last count, and before their status goes away.
  if (observeHost_)
    for (const auto& rig : retired_)
      for (const auto& block : rig->blocks)
        if (block.a2Delay && std::ranges::find(rig_->blocks, block.asset, &Block::asset) == rig_->blocks.end())
          std::get<ModelAsset>(block.asset)->stage.stopA2Worker();
  accountA2LateStops();
  // If that was the last allowed late block, a provider which this edit had
  // already published must not play on. Its next callback goes to the CPU.
  if (observeHost_ && rig_->hasA2Gpu)
    for (const auto& block : rig_->blocks) {
      if (!block.settings.enabled || !block.a2Delay) continue;
      auto& asset = *std::get<ModelAsset>(block.asset);
      if (!std::exchange(asset.a2Settled, true) && a2LateStops_ >= a2LateLimit) asset.stage.stopA2AtLimit();
    }
  retired_.clear();
  return true;
}

bool Processor::retryA2(const std::bitset<maxBlocks>& pending, a2::ObservedBlock::Token shape) noexcept {
  // The logical edit is already committed. Never prepare the published
  // reserve in place, copy its audio cursors, or record another undo step.
  // Only a missing or superseded observation leaves a capacity retry owed.
  const auto stale = [&] { return observeHost_ && (!shape || shape != controlShape()); };
  if (!rig_->gpuRequested || rig_->route || a2LateStops_ >= a2LateLimit ||
      gpuProtection_.dropouts.load(std::memory_order_relaxed)) return true;
  if (stale()) return false;
  try {
    auto next = std::make_unique<Rig>(*rig_);
    bool changed = false;
    for (std::size_t i = 0; i < next->blocks.size(); ++i) {
      if (!pending[i]) continue;
      auto& block = next->blocks[i];
      if (observeHost_) {
        block.a2Cells.hasCapacity = next->hasA2Position(block);
        if (!block.a2Cells.hasCapacity) continue;
        // A refused row can become eligible on a later callback shape.
        // It must not cancel a different sibling's valid promotion.
        if (block.a2Cells.measured && !block.a2Cells.select(shape, {}).eligible) continue;
      }
      const auto& previous = *std::get<ModelAsset>(block.asset);
      auto asset = std::make_shared<Asset<NamStage>>();
      asset->bytes = previous.bytes;
      // A deferred promotion keeps the same logical model displayed by the
      // editor. Its DSP asset is new, while its UI identity remains stable.
      asset->identity = previous.identity;
      asset->stage.load(*asset->bytes);
      accountA2LateStops();
      if (a2LateStops_ >= a2LateLimit || gpuProtection_.dropouts.load(std::memory_order_relaxed)) return true;
      if (stale()) return false;
      asset->stage.prepare(ChainRate::processingRate(rigRate_), rigFrames_, block.settings.modelSize,
                           *asset->bytes, rigRate_, a2::providerConfig, false, block.a2Delay,
                           observeHost_ ? a2::ObservedBlock::frames(shape) : rigFrames_,
                           observeHost_ ? &block.a2Cells : nullptr);
      if (!asset->stage.a2Prepared()) {
        // A reader may have entered while the provider was starting.
        // Keep the original DSP and its running delay intact. Only the
        // unpublished copy can carry a different refusal to the editor.
        const auto reason = asset->stage.a2PreparationReason();
        if (!reason.empty()) {
          block.a2RetryFailure = reason;
          changed = true;
        }
        continue;
      }
      if (!asset->stage.continueA2Reserve(previous.stage)) continue;
      block.a2RetryFailure = {};
      block.a2Observation = shape;
      block.a2Cells = {};
      block.asset = std::move(asset);
      changed = true;
    }
    if (stale()) return false;
    if (!changed) return true;
    next->summarize(); // Rebind the cached compact pointers to the fresh assets.
    next->updateGpuDelay();
    next->captureGeneration = ++captureGeneration_;
    if (next->gpuChainSamples != rig_->gpuChainSamples ||
        gpuProtection_.dropouts.load(std::memory_order_relaxed)) return true;
    if (observeHost_) {
      // Finish all potentially throwing work before the pointer exchange.
      retired_.reserve(retired_.size() + 1);
      if (!published_.promote(next.get(), [&] {
            accountA2LateStops();
            return a2LateStops_ < a2LateLimit && !stale() &&
                   !gpuProtection_.dropouts.load(std::memory_order_relaxed);
          })) return false;
      retired_.push_back(std::move(rig_));
      rig_ = std::move(next);
    } else {
      exchangeRig(std::move(next));
    }
    reclaimRetired(false);
  } catch (...) {
    // A failed optional promotion leaves the delayed CPU rig authoritative.
  }
  return true;
}

Processor::~Processor() {
  stopA2CaptureExport();
  stopA2Observation();
}

bool Processor::enableA2CaptureExport(std::filesystem::path directory, std::string_view format) {
  // This is only called from an explicit host opt-in, before playback.
  if (captureExportThread_.joinable() || directory.empty() ||
      std::getenv("TONE3000_A2_CAPTURE_START_SAMPLE") ||
      std::getenv("TONE3000_A2_CAPTURE_START_NS") ||
      (format != "vst3" && format != "au" && format != "clap" && format != "aax" &&
       format != "standalone")) return false;
#if defined(_WIN32)
  return false; // The release capture path is macOS only; no insecure pathname fallback.
#else
  std::uint8_t unset = 0;
  if (!captureExportMode_.compare_exchange_strong(unset, 2, std::memory_order_acq_rel)) return false;
  try {
    captureExportDirectoryFd_ = openCaptureDirectory(directory);
    if (captureExportDirectoryFd_ < 0) {
      captureExportMode_.store(0, std::memory_order_release);
      return false;
    }
    captureExportFormat_ = format;
    static std::atomic<std::int64_t> nextInstance{0};
    captureExportInstanceId_ = ++nextInstance;
    captureExportEnabled_.store(true, std::memory_order_release);
    captureExportConsumerRunning_.store(true, std::memory_order_release);
    captureExportThread_ = std::thread([this] { runA2CaptureExport(); });
    return true;
  } catch (...) {
    if (captureExportDirectoryFd_ >= 0) ::close(captureExportDirectoryFd_);
    captureExportDirectoryFd_ = -1;
    captureExportEnabled_.store(false, std::memory_order_release);
    captureExportConsumerRunning_.store(false, std::memory_order_release);
    captureExportMode_.store(0, std::memory_order_release);
    return false;
  }
#endif
}

void Processor::queueA2CaptureExport(std::unique_ptr<A2Capture> capture) noexcept {
  // This is a single-capture ownership handoff. Retirement sets running=false
  // before its exchange; a concurrent producer rechecks it after publication.
  if (!capture || !capture->timing || capture->timing->count == 0 ||
      !capture->automaticExport || !capture->ticket ||
      capture->ticket != captureExportOwnedTicket_.load(std::memory_order_acquire)) return;
  try {
    auto* raw = capture.release();
    A2Capture* expected = nullptr;
    if (!captureExportPending_.compare_exchange_strong(expected, raw, std::memory_order_acq_rel)) {
      writeA2CaptureExport(std::unique_ptr<A2Capture>(raw));
      return;
    }
    if (!captureExportConsumerRunning_.load(std::memory_order_acquire))
      if (auto* pending = captureExportPending_.exchange(nullptr, std::memory_order_acq_rel))
        writeA2CaptureExport(std::unique_ptr<A2Capture>(pending));
  } catch (...) {}
}

void Processor::finishA2CaptureExportWorker() noexcept {
  captureExportConsumerRunning_.store(false, std::memory_order_release);
  if (auto* pending = captureExportPending_.exchange(nullptr, std::memory_order_acq_rel))
    writeA2CaptureExport(std::unique_ptr<A2Capture>(pending));
  captureExportEnabled_.store(false, std::memory_order_release);
}

void Processor::stopA2CaptureExport() noexcept {
  if (!captureExportThread_.joinable()) return;
  captureExportSuspended_.store(true, std::memory_order_release);
  captureExportEnabled_.store(false, std::memory_order_release);
  captureExportStop_.store(true, std::memory_order_release);
  captureExportThread_.join();
  if (auto* pending = captureExportPending_.exchange(nullptr, std::memory_order_acq_rel))
    writeA2CaptureExport(std::unique_ptr<A2Capture>(pending));
  // Destruction is control-side and audio is quiescent. Retire any window
  // that remained Writing at the worker's bounded deadline.
  if (auto remaining = takeA2CaptureImpl(
          true, std::chrono::steady_clock::time_point::max(), 0, A2CaptureTake::Lifecycle))
    writeA2CaptureExport(std::move(remaining));
#if !defined(_WIN32)
  if (captureExportDirectoryFd_ >= 0) ::close(captureExportDirectoryFd_);
  captureExportDirectoryFd_ = -1;
#endif
}

void Processor::runA2CaptureExport() noexcept {
  struct Finished {
    Processor& owner;
    ~Finished() { owner.finishA2CaptureExportWorker(); }
  } finished{*this};
  const auto warn = []() noexcept {
    try { pulp::runtime::log_warn("TONE3000 A2 raw capture export failed"); } catch (...) {}
  };
  try {
    bool armed = false;
    bool publishedWindow = false;
    std::uint64_t ownedTicket = 0;
    std::unique_ptr<A2Capture> captured;
    const auto started = std::chrono::steady_clock::now();
    const auto armDeadline = [&]() noexcept {
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
      const auto overrideTicks = testCaptureArmDeadlineTicks_.load(std::memory_order_acquire);
      if (overrideTicks > 0)
        return std::chrono::steady_clock::time_point{std::chrono::steady_clock::duration{overrideTicks}};
#endif
      return started + std::chrono::minutes(5);
    };
    for (;;) {
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
      if (const auto mode = testCaptureWorkerLoopPauseMode_.load(std::memory_order_acquire);
          mode == 1 || (mode == 2 && armed)) {
        if (!testA2CapturePause([this] {
              return testCaptureWorkerLoopPauseMode_.load(std::memory_order_acquire) != 0 &&
                  !captureExportStop_.load(std::memory_order_acquire);
            }, testCaptureWorkerLoopReached_, 1)) return;
      }
      if (testCaptureBarrierExpired_.load(std::memory_order_acquire)) return;
#endif
      const auto deadline = armDeadline();
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
      testCaptureWorkerDeadlineSeenTicks_.store(deadline.time_since_epoch().count(), std::memory_order_release);
#endif
      if (auto* pending = captureExportPending_.exchange(nullptr, std::memory_order_acq_rel))
        captured.reset(pending);
      if (captureExportStop_.load(std::memory_order_acquire) || captured) break;
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
      if (testCaptureAfterQueuePause_.load(std::memory_order_acquire)) {
        if (!testA2CapturePause([this] {
              return testCaptureAfterQueuePause_.load(std::memory_order_acquire) &&
                  !captureExportStop_.load(std::memory_order_acquire);
            }, testCaptureAfterQueueReached_, 3)) return;
      }
#endif
      // An opt-in worker cannot wait indefinitely for admission or a live GPU
      // delivery, including while a host activation is suspended. The short
      // override exists only in the headless test.
      // The same bound covers admission, a suspended activation, collection,
      // and recovery after an empty window was cancelled by the host.
      if (publishedWindow && captureExportArmedGeneration_.load(std::memory_order_acquire) == 0) {
        armed = false;
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
        testCaptureWorkerArmed_.store(false, std::memory_order_release);
        testCaptureWorkerReconciled_.store(true, std::memory_order_release);
#endif
        // One worker owns one window. Its finished lifecycle capture may be
        // queued just after the queue check above; the finalizer drains it.
        return;
      }
      if (std::chrono::steady_clock::now() >= deadline) {
        if (armed) {
          auto grace = deadline + std::chrono::seconds(2);
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
          if (const auto overrideMs = testCaptureGraceMs_.load(std::memory_order_acquire); overrideMs > 0)
            grace = deadline + std::chrono::milliseconds(overrideMs);
#endif
          do {
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
            testCaptureGraceTakeCount_.fetch_add(1, std::memory_order_release);
#endif
            captured = takeA2CaptureImpl(true, grace, ownedTicket, A2CaptureTake::Deadline);
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
            if (testCaptureBarrierExpired_.load(std::memory_order_acquire)) return;
#endif
            if (captured) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
          } while (std::chrono::steady_clock::now() < grace);
        }
        if (captured) break;
        warn();
        return;
      }
      if (!captureExportSuspended_.load(std::memory_order_acquire)) {
        if (!armed) {
          const auto ready = captureExportReadyGeneration_.load(std::memory_order_acquire);
          if (ready != 0) {
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
            if (testCaptureArmPause_.load(std::memory_order_acquire)) {
              if (!testA2CapturePause([this] {
                    return testCaptureArmPause_.load(std::memory_order_acquire) &&
                        !captureExportStop_.load(std::memory_order_acquire);
                  }, testCaptureArmReached_, 4)) return;
            }
#endif
            const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
            armed = now > 0 && armA2CaptureImpl(static_cast<std::uint64_t>(now), ready, deadline,
                                                 &publishedWindow);
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
            if (testCaptureBarrierExpired_.load(std::memory_order_acquire)) return;
#endif
            if (armed) ownedTicket = captureExportOwnedTicket_.load(std::memory_order_acquire);
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
            testCaptureWorkerArmed_.store(armed, std::memory_order_release);
            testCaptureWorkerAttempted_.store(true, std::memory_order_release);
#endif
          }
        } else if ((captured = takeA2CaptureImpl(
                        false, deadline, ownedTicket, A2CaptureTake::Worker))) {
          break;
        } else {
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
          if (testCaptureBarrierExpired_.load(std::memory_order_acquire)) return;
#endif
          // A host reprepare can cancel an armed window before its first row.
          // With no partial trace to queue, retire this one-window worker.
          // No rig lock is needed for cancellation: the lifecycle path clears
          // this generation after detaching its window under that lock.
          if (captureExportArmedGeneration_.load(std::memory_order_acquire) == 0) {
            armed = false;
            return;
          }
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
          if (!armed) testCaptureWorkerArmed_.store(false, std::memory_order_release);
#endif
        }
      }
      std::this_thread::sleep_until(std::min(deadline,
          std::chrono::steady_clock::now() + std::chrono::milliseconds(25)));
    }
    if (!captured && armed) captured = takeA2CaptureImpl(
        true, armDeadline(), ownedTicket,
        captureExportStop_.load(std::memory_order_acquire) ? A2CaptureTake::Lifecycle : A2CaptureTake::Worker);
    writeA2CaptureExport(std::move(captured));
  } catch (...) {
    // Optional evidence must never affect host playback or destruction.
    warn();
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
    testCaptureExportCaught_.fetch_add(1, std::memory_order_release);
#endif
  }
}

void Processor::writeA2CaptureExport(std::unique_ptr<const A2Capture> captured) noexcept {
  const auto warn = []() noexcept {
    try { pulp::runtime::log_warn("TONE3000 A2 raw capture export failed"); } catch (...) {}
  };
  try {
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
    if (captured && captured->deadlineDetached)
      testCaptureDeadlineVerdictSeen_.store(captured->exportWindowFailed ? 2 : 1,
                                             std::memory_order_release);
#endif
    if (!captured || !captured->timing || captured->timing->count == 0 ||
        !captured->automaticExport || !captured->ticket ||
        captured->ticket != captureExportOwnedTicket_.load(std::memory_order_acquire)) return;
#if defined(_WIN32)
    return;
#else
    const auto processId = static_cast<std::int64_t>(getpid());
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
    const auto fault = [](int phase, void* context) {
      auto& armed = static_cast<Processor*>(context)->testCaptureExportFault_;
      int expected = phase;
      if (armed.compare_exchange_strong(expected, 0)) {
        if (phase == 7) armCaptureAllocationFailureForTest(phase);
        else throw std::bad_alloc();
      }
    };
    const auto raw = exportA2CaptureText(*captured, processId, captureExportInstanceId_, fault, this);
    fault(4, this); // after text construction, before its cleanup
#else
    const auto raw = exportA2CaptureText(*captured, processId, captureExportInstanceId_);
#endif
    if (!raw) { warn(); return; }
    const auto folder = "a2-" + captureExportFormat_ + "-p" + std::to_string(processId) +
                        "-i" + std::to_string(captureExportInstanceId_);
    if (::mkdirat(captureExportDirectoryFd_, folder.c_str(), 0700) != 0) { warn(); return; }
    CaptureFd folderFd(::openat(captureExportDirectoryFd_, folder.c_str(),
                                O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (folderFd.get() < 0 || ::fchmod(folderFd.get(), 0700) != 0) { warn(); return; }
    const auto finalName = a2CaptureFilenameForExport(*captured);
    CaptureFd output(::openat(folderFd.get(), "raw.json.partial",
                              O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (output.get() < 0 || ::fchmod(output.get(), 0600) != 0) { warn(); return; }
    if (!writeCaptureBytes(output.get(), *raw) || ::fsync(output.get()) != 0 ||
        ::linkat(folderFd.get(), "raw.json.partial", folderFd.get(), finalName, 0) != 0) {
      warn(); // Preserve a failed partial file for diagnosis.
      return;
    }
    if (::unlinkat(folderFd.get(), "raw.json.partial", 0) != 0) warn();
#endif
  } catch (...) {
    warn();
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
    testCaptureExportCaught_.fetch_add(1, std::memory_order_release);
#endif
  }
}

void Processor::release() {
  captureExportSuspended_.store(true, std::memory_order_release);
  captureExportReadyGeneration_.store(0, std::memory_order_release);
  if (captureExportThread_.joinable()) queueA2CaptureExport(takeA2CaptureImpl(
      true, std::chrono::steady_clock::time_point::max(), 0, A2CaptureTake::Lifecycle));
  // No rendering during release. Stop any pending promotion before host
  // deactivation and invalidate observations from this activation.
  {
    std::lock_guard lock(rigMutex_);
    rigPrepared_ = false;
    cancelA2Capture();
    rig_->captureGeneration = ++captureGeneration_;
    deferredA2_.reset();
    observedBlock_.reset();
    retired_.clear();
    for (auto& block : rig_->blocks) {
      if (!block.isA2()) continue;
      std::get<ModelAsset>(block.asset)->stage.releaseA2();
      block.a2Delay = false;
      block.a2Observation = 0;
      block.a2RetryFailure = {};
      block.a2Cells = {};
    }
    rig_->updateGpuDelay();
    updateLatency();
  }
  stopA2Observation();
}

void Processor::stopA2Observation() noexcept {
  {
    std::lock_guard guard(observationMutex_);
    observationStop_ = true;
    observationPending_ = observationWatch_ = false;
  }
  observationWake_.notify_one();
  if (observationThread_.joinable()) observationThread_.join();
}

// Control side only, under rigMutex_. Native AU and VST3 do not promise
// non-realtime maintenance ticks. A restored GPU preference must also
// work when no editor opens. The audio writer never signals or waits.
void Processor::scheduleA2Observation() noexcept {
  if (!observeHost_) return;
  // A CPU selection or dropout cancels promotion, but a retired rig may
  // still own the last reference to a provider or a delayed CPU reserve.
  const bool enabled = rig_->gpuRequested && !rig_->route && !gpuProtection_.dropouts.load();
  const bool promote = enabled && a2LateStops_ < a2LateLimit;
  if (!promote) deferredA2_.reset();
  const bool needed = rigPrepared_ && (
      (promote && (deferredA2_.any() || std::ranges::any_of(rig_->blocks, &Block::waitingForShape))) ||
      std::ranges::any_of(retired_, [](const auto& rig) {
        return std::ranges::any_of(rig->blocks, &Block::a2Delay);
      }));
  std::lock_guard guard(observationMutex_);
  // The last stopped provider still needs to park after admission closes.
  const bool watch = rigPrepared_ && enabled && (rig_->hasA2Gpu || (a2ParkedAt_ && needed));
  if (watch && !observationWatch_) {
    a2IdleSince_ = std::chrono::steady_clock::now();
    a2LastCount_ = a2Callbacks_.load();
  }
  if (needed == observationPending_ && watch == observationWatch_ &&
      ((!needed && !watch) || observationThread_.joinable())) return;
  observationWatch_ = watch;
  observationPending_ = needed;
  if ((needed || watch) && !observationThread_.joinable()) {
    observationStop_ = false;
    try {
      observationThread_ = std::thread([this] {
        std::unique_lock worker(observationMutex_);
        while (!observationStop_) {
          observationWake_.wait(worker, [this] { return observationPending_ || observationWatch_ || observationStop_; });
          a2::ObservationBackoff idle;
          while ((observationPending_ || observationWatch_) && !observationStop_) {
            const bool pending = observationPending_;
            const auto delay = pending ? idle.next() : a2IdlePoll;
            const auto interval = observationWatch_ ? std::min(delay, a2IdlePoll) : delay;
            if (observationWake_.wait_for(worker, interval, [this, pending] {
                  return observationStop_ || observationPending_ != pending ||
                         (!pending && !observationWatch_);
                })) break;
            worker.unlock();
            // Even without a confirmed shape, reclaim retired leases and
            // notice protection that tripped since the last control edit.
            serviceA2Control();
            worker.lock();
          }
        }
      });
    } catch (...) {
      // Keep the aligned CPU reserve. Editor idle can still service it.
      return;
    }
  }
  observationWake_.notify_all();
}

// Build an idle reserve from past inputs or carry the playing reserve
// forward unchanged. Never carry the outgoing worker or lease.
bool Processor::parkA2(std::uint64_t callbacks, bool playing) noexcept {
  // The ticket is sampled before this check. Reject an existing writer
  // before reading history. Any later one changes the ticket, including
  // a writer which wraps the ring and leaves its cursor unchanged.
  if (!playing && readers_.load()) return false;
  try {
    auto next = std::make_unique<Rig>(*rig_);
    accountA2LateStops();
    // A block leaves its provider for one of two reasons, see
    // canReleaseWhilePlaying(). An idle host only prepares a new start.
    const auto leaves = [&](const Block& block) {
      if (!block.settings.enabled || !block.a2Delay) return false;
      const auto& stage = std::get<ModelAsset>(block.asset)->stage;
      return playing ? stage.canReleaseWhilePlaying(a2LateStops_ >= a2LateLimit)
                     : stage.idleAction() != NamStage::IdleAction::keep;
    };
    std::bitset<maxBlocks> leaving;
    for (std::size_t i = 0; i < next->blocks.size(); ++i) {
      auto& block = next->blocks[i];
      if (!leaves(rig_->blocks[i])) continue;
      leaving.set(i);
      const auto& old = *std::get<ModelAsset>(rig_->blocks[i].asset);
      auto asset = std::make_shared<Asset<NamStage>>();
      asset->bytes = old.bytes;
      asset->identity = old.identity;
      asset->stage.load(*asset->bytes);
      block.asset = asset;
      prepareBlock(*next, block, true, nullptr, true);
      if ((!block.waitingForShape() && block.a2RetryFailure != "deadline_limit") ||
          !asset->stage.continueA2Idle(old.stage, playing)) return false;
      inheritControlEq(block, rig_->blocks[i]);
    }
    if (leaving.none()) return false;
    if (a2LateStops_ >= a2LateLimit)
      for (auto& block : next->blocks)
        if (block.waitingForShape()) block.a2RetryFailure = "deadline_limit";
    next->summarize();
    next->updateGpuDelay();
    next->captureGeneration = ++captureGeneration_;
    retired_.reserve(retired_.size() + 1);
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
    if (testBeforeParkPublish_) testBeforeParkPublish_(testParkContext_);
#endif
    if (!published_.promote(next.get(), [&] {
          accountA2LateStops();
          for (std::size_t i = 0; i < rig_->blocks.size(); ++i)
            if (leaving[i] && !leaves(rig_->blocks[i])) return false;
          if (gpuProtection_.dropouts.load()) return false;
          // A running delay transfers intact, with no replay snapshot.
          if (playing) return true;
          if (readers_.load() || a2Callbacks_.load() != callbacks) return false;
          // The quiet bit remains set until the CAS. A reader that gets the
          // old rig clears it and vetoes the swap. If the CAS wins, the
          // reader gets the new reserve at exactly the replayed position.
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
          testParkPoint(TestParkPoint::claimed);
#endif
          return true;
        }, !playing)) return false;
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
    testParkPoint(TestParkPoint::published);
#endif
    retired_.push_back(std::move(rig_));
    rig_ = std::move(next);
    a2ParkedAt_ = playing ? a2Callbacks_.load() : callbacks;
    reclaimRetired(false);
    return true;
  } catch (...) {
    return false; // Keep the current rig on any preparation failure.
  }
}

bool Processor::serviceA2Control() {
  return serviceA2ControlAt(std::chrono::steady_clock::now());
}

bool Processor::serviceA2ControlAt(std::chrono::steady_clock::time_point now) {
  // Never wait for a control edit or a retired reader.
  std::unique_lock lock(rigMutex_, std::try_to_lock);
  if (!lock || !rigPrepared_ || !reclaimRetired(false)) return false;
  if (observeHost_ && rig_->hasA2Gpu && rig_->gpuRequested && !rig_->route &&
      !gpuProtection_.dropouts.load()) {
    accountA2LateStops();
    const auto count = a2Callbacks_.load();
    if (count != a2LastCount_) {
      a2LastCount_ = count;
      a2IdleSince_ = now;
      const bool leaving = std::ranges::any_of(rig_->blocks, [this](const Block& block) {
        return block.settings.enabled && block.a2Delay &&
               std::get<ModelAsset>(block.asset)->stage.canReleaseWhilePlaying(a2LateStops_ >= a2LateLimit);
      });
      if (leaving && parkA2(count, true)) {
        scheduleA2Observation();
        return true;
      }
    } else if (count && now - a2IdleSince_ >= a2IdleLimit) {
      a2IdleSince_ = now;
      if (parkA2(count)) {
        scheduleA2Observation();
        return true;
      }
    }
  }
  const auto shape = controlShape();
  if (observeHost_ && (!shape || gpuProtection_.dropouts.load(std::memory_order_relaxed))) {
    scheduleA2Observation();
    return false;
  }
  auto pending = deferredA2_;
  if (observeHost_ && rig_->gpuRequested && !rig_->route && a2LateStops_ < a2LateLimit) {
    for (std::size_t i = 0; i < rig_->blocks.size(); ++i) {
      const auto& block = rig_->blocks[i];
      if (block.waitingForShape() && block.a2Cells.select(shape, {}).eligible) pending.set(i);
    }
  }
  const bool serviced = pending.any() && retryA2(pending, shape);
  if (serviced) deferredA2_.reset();
  scheduleA2Observation();
  return serviced;
}

void Processor::updateTail() {
  std::array<int, 4> laneTails{};
  if (ChainRate::processingRate(rigRate_) == ChainRate::baseRate)
    for (const auto& block : rig_->blocks) {
      if (!block.settings.enabled) continue;
      if (const auto ir = std::get_if<IrAsset>(&block.asset))
        laneTails[static_cast<std::size_t>(block.lane)] += (*ir)->stage.tailSamples();
    }
  const auto chainTail = laneTails[1] + std::max(laneTails[0], laneTails[2]) + laneTails[3];
  const int samples = static_cast<int>(std::ceil(chainTail * rigRate_ / ChainRate::baseRate));
  if (tailSamples_.exchange(samples, std::memory_order_relaxed) != samples)
    flag_tail_changed();
}

void Processor::Rig::updateGpuDelay() noexcept {
  gpuChainSamples = 0;
  hasA2Gpu = false;
  for (const auto& block : blocks) {
    if (!block.settings.enabled) continue;
    if (const auto model = std::get_if<ModelAsset>(&block.asset)) {
      gpuChainSamples += (*model)->stage.latencySamples();
      hasA2Gpu |= (*model)->stage.a2Prepared();
    }
  }
}

int Processor::gpuHostLatency() const {
  // The serial stages share one conversion boundary. Round their sum once.
  return static_cast<int>(std::lround(rig_->gpuChainSamples * rigRate_ / ChainRate::baseRate));
}

void Processor::updateLatency() {
  const int samples = conversionLatency_ + gpuHostLatency();
  if (latency_.exchange(samples, std::memory_order_relaxed) != samples) flag_latency_changed();
}

bool Processor::armA2Capture(std::uint64_t earliestNs) {
  return armA2CaptureImpl(earliestNs, 0, std::chrono::steady_clock::time_point::max());
}

bool Processor::armA2CaptureImpl(std::uint64_t earliestNs, std::uint64_t expectedGeneration,
                                 std::chrono::steady_clock::time_point deadline,
                                 bool* publishedForWorker) {
  const auto mode = captureExportMode_.load(std::memory_order_acquire);
  if ((expectedGeneration && mode != 2) || (!expectedGeneration && mode == 2)) return false;
  std::unique_lock lock(rigMutex_, std::defer_lock);
  if (expectedGeneration) {
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
    if (std::chrono::steady_clock::now() < deadline)
      testCaptureArmStartedBeforeDeadline_.fetch_add(1, std::memory_order_release);
#endif
    while (!lock.try_lock()) {
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
      testCaptureArmTryLockFailures_.fetch_add(1, std::memory_order_release);
#endif
      if (std::chrono::steady_clock::now() >= deadline) return false;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  } else {
    lock.lock();
  }
  const auto automaticReady = [&] {
    return expectedGeneration && std::chrono::steady_clock::now() < deadline &&
        rig_->captureGeneration == expectedGeneration &&
        captureExportReadyGeneration_.load(std::memory_order_acquire) == expectedGeneration;
  };
  if (!earliestNs || (expectedGeneration && !automaticReady()) ||
      captureExportSuspended_.load(std::memory_order_acquire) ||
      activeCapture_ || !observeHost_ || !rigPrepared_ || !rig_->gpuRequested ||
      !rig_->hasA2Gpu || rig_->route || rig_->blocks.size() != 1 || !supportsGpuHostRate(rigRate_))
    return false;
  const auto shape = controlShape();
  const auto& block = rig_->blocks.front();
  if (!shape || !block.settings.enabled || shape != block.a2Observation || !block.isA2()) return false;
  const auto& asset = *std::get<ModelAsset>(block.asset);
  const auto status = asset.stage.a2Status();
  if (!asset.stage.a2Prepared() || !status.providerActive || !status.tier) return false;
  // The provider request already bound the selected tier and artifact digest
  // while preparing the rig. Do not parse NAM JSON on the export worker.
  const auto modelId = asset.stage.a2CaptureModelId();
  const auto artifactSha = asset.stage.a2CaptureArtifactSha();
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
  const auto fault = [&](int phase) {
    int expected = phase;
    if (testCaptureExportFault_.compare_exchange_strong(expected, 0))
      armCaptureAllocationFailureForTest(phase);
  };
#endif
  const auto tier = status.tier->kind == A2Model::Kind::Lite ? "tone3000-a2-lite-" : "tone3000-a2-full-";
  const auto prefix = std::string(tier) + std::to_string(status.tier->index) + "-";
  if (!modelId.starts_with(prefix) || modelId.size() != prefix.size() + 64 ||
      artifactSha.size() != 64) return false;
  if (!expectedGeneration) {
    std::uint8_t unset = 0;
    if (!captureExportMode_.compare_exchange_strong(unset, 1, std::memory_order_acq_rel) &&
        unset != 1) return false;
  }
  auto result = std::make_unique<A2Capture>();
  result->rigGeneration = rig_->captureGeneration;
  result->child = status.tier->index;
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
  fault(5); // immediately before allocating the selected model ID string
#endif
  result->modelId = modelId;
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
  fault(6); // immediately before allocating the artifact digest string
#endif
  result->modelSha256 = artifactSha;
  result->calibration = asset.stage.a2AdmissionId();
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
  // The simulated provider has no record. Exercise recordId validation only
  // for the targeted fault case with a syntactically valid diagnostic ID.
  if (testCaptureExportFault_.load(std::memory_order_acquire) == 7)
    result->calibration = status.tier->kind == A2Model::Kind::Lite
        ? "Mac17,7-26C62-lite.json" : "Mac17,7-26C62-full.json";
#endif
  result->worker = status.worker;
  result->addedLatency = gpuHostLatency();
  result->reportedLatency = latency_samples();
  result->automaticExport = expectedGeneration != 0;
  // The worker may have spent time allocating identity. Recheck the live
  // generation while still holding the rig mutex before publishing a ticket.
  if (expectedGeneration && !automaticReady()) return false;
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
  bool beforePublishRefused = false;
  const bool published = shape == controlShape() && callbackWindow_.arm(
#else
  if (shape != controlShape() || !callbackWindow_.arm(
#endif
          earliestNs, static_cast<std::uint32_t>(rigRate_), a2::ObservedBlock::frames(shape),
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
          [this, expectedGeneration, &automaticReady, &result, &beforePublishRefused]() noexcept {
#else
          [this, expectedGeneration, &automaticReady, &result]() noexcept {
#endif
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
            if (testCaptureBeforePublishPause_.load(std::memory_order_acquire)) {
              if (!testA2CapturePause([this] {
                    return testCaptureBeforePublishPause_.load(std::memory_order_acquire) &&
                        !captureExportStop_.load(std::memory_order_acquire);
                  }, testCaptureBeforePublishReached_, 5)) return false;
            }
#endif
            if (expectedGeneration && !automaticReady()) {
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
              beforePublishRefused = true;
#endif
              return false;
            }
            if (expectedGeneration) {
              // Publish ownership before CallbackWindow publishes its ticket.
              // Lifecycle detaches under the same rig lock after arming has
              // finished publishing the ticket and identity.
              result->ticket = callbackWindow_.publishingTicketForControl();
              captureExportOwnedTicket_.store(result->ticket, std::memory_order_release);
              captureExportArmedGeneration_.store(expectedGeneration, std::memory_order_release);
            }
            return true;
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
          });
  // CallbackWindow::arm restores Idle before returning false. Acknowledging
  // inside BeforePublish would let the control observe the old Control state.
  if (beforePublishRefused)
    testCaptureBeforePublishRefused_.store(true, std::memory_order_release);
  if (!published) return false;
#else
          })) return false;
#endif
  // This worker has spent its one window even if a lifecycle change now
  // rolls back an empty ticket. A refusal before publication may retry.
  if (publishedForWorker) *publishedForWorker = true;
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
  if (testCapturePostArmPause_.load(std::memory_order_acquire)) {
    // The ticket and ownership are already published. Even an expired test
    // pause must finish assigning activeCapture_ for lifecycle collection.
    testA2CapturePause([this] {
          return testCapturePostArmPause_.load(std::memory_order_acquire) &&
              !captureExportStop_.load(std::memory_order_acquire);
        }, testCapturePostArmReached_, 6);
  }
#endif
  if (expectedGeneration && !automaticReady()) {
    if (callbackWindow_.rollbackEmpty()) {
      captureExportArmedGeneration_.store(0, std::memory_order_release);
      captureExportOwnedTicket_.store(0, std::memory_order_release);
      return false;
    }
    // A callback owns or has finished the ticket. Preserve every row and
    // attach the diagnostic verdict only while the window is still writable.
    callbackWindow_.markFailed();
  }
  if (!expectedGeneration) result->ticket = callbackWindow_.activeTicket();
  if (!result->ticket) return false;
  activeCapture_ = std::move(result);
  return true;
}

std::unique_ptr<Processor::A2Capture> Processor::takeA2Capture(bool includePartial) {
  return takeA2CaptureImpl(includePartial, std::chrono::steady_clock::time_point::max(),
                           0, A2CaptureTake::Manual);
}

std::unique_ptr<Processor::A2Capture> Processor::takeA2CaptureImpl(
    bool includePartial, std::chrono::steady_clock::time_point deadline,
    std::uint64_t expectedTicket, A2CaptureTake disposition) {
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
  const auto takeSequence = disposition == A2CaptureTake::Worker ?
      testCaptureTakeSequence_.fetch_add(1, std::memory_order_acq_rel) + 1 : 0;
  // The crossing test controls only this worker collection clock. Product
  // builds use the unchanged steady-clock checks below.
  const auto expiredForTake = [this, deadline, disposition]() noexcept {
    if (disposition == A2CaptureTake::Worker) {
      const auto until = testCaptureTakeDeadlineTicks_.load(std::memory_order_acquire);
      const auto now = testCaptureTakeNowTicks_.load(std::memory_order_acquire);
      if (until > 0 && now > 0) {
        testCaptureTakeClockUsed_.store(true, std::memory_order_release);
        return now >= until;
      }
    }
    return std::chrono::steady_clock::now() >= deadline;
  };
#endif
  std::unique_lock lock(rigMutex_, std::defer_lock);
  if (deadline == std::chrono::steady_clock::time_point::max()) {
    lock.lock();
  } else {
    while (!lock.try_lock()) {
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
      if (takeSequence) testCaptureTakeTryLockFailures_.fetch_add(1, std::memory_order_release);
#endif
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
      if (expiredForTake()) {
        if (takeSequence) testCaptureExpiredTakeSequence_.store(takeSequence, std::memory_order_release);
        return {};
      }
#else
      if (std::chrono::steady_clock::now() >= deadline) return {};
#endif
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
      if (disposition == A2CaptureTake::Worker &&
          testCaptureTakeRetryPause_.load(std::memory_order_acquire)) {
        testCaptureContendedTakeSequence_.store(takeSequence, std::memory_order_release);
        if (!testA2CapturePause([this] {
              return testCaptureTakeRetryPause_.load(std::memory_order_acquire) &&
                  !captureExportStop_.load(std::memory_order_acquire);
            }, testCaptureTakeRetryReached_, 2)) return {};
      }
#endif
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
  if (disposition == A2CaptureTake::Worker &&
      testCaptureBarrierExpired_.load(std::memory_order_acquire)) return {};
#endif
  if (!activeCapture_ || callbackWindow_.activeTicket() != activeCapture_->ticket) return {};
  if (disposition == A2CaptureTake::Manual) {
    if (activeCapture_->automaticExport) return {};
  } else if (disposition == A2CaptureTake::Lifecycle) {
    // Arm and this ownership read use the same rig mutex. A published window
    // cannot be cancelled before its ticket and identity have been assigned.
    const auto owned = captureExportOwnedTicket_.load(std::memory_order_acquire);
    if (!owned || !activeCapture_->automaticExport || activeCapture_->ticket != owned) return {};
  } else if (!expectedTicket || !activeCapture_->automaticExport ||
             activeCapture_->ticket != expectedTicket) return {};
  // The lock may become available just after the last expiry check in the
  // retry loop. Classify at detachment under that lock, before taking rows.
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
  if (disposition == A2CaptureTake::Worker && expiredForTake()) {
#else
  if (disposition == A2CaptureTake::Worker && std::chrono::steady_clock::now() >= deadline) {
#endif
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
    testCapturePostAcquireDeadlineCount_.fetch_add(1, std::memory_order_release);
    testCaptureClassifiedTakeSequence_.store(takeSequence, std::memory_order_release);
#endif
    disposition = A2CaptureTake::Deadline;
    includePartial = true;
  }
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
  const bool graceSawWriting = !takeSequence && disposition == A2CaptureTake::Deadline &&
      callbackWindow_.writingForTest();
#endif
  auto snapshot = callbackWindow_.take(includePartial);
  if (!snapshot) {
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
    if (graceSawWriting && callbackWindow_.writingForTest())
      testCaptureGraceSawWritingCount_.fetch_add(1, std::memory_order_release);
#endif
    return {};
  }
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
  if (!takeSequence && disposition == A2CaptureTake::Deadline)
    testCaptureGraceSuccessfulTakeCount_.fetch_add(1, std::memory_order_release);
  if (takeSequence && disposition == A2CaptureTake::Deadline &&
      testCaptureClassifiedTakeSequence_.load(std::memory_order_acquire) == takeSequence)
    testCapturePostAcquireDetachCount_.fetch_add(1, std::memory_order_release);
#endif
  captureExportArmedGeneration_.store(0, std::memory_order_release);
  activeCapture_->exportWindowFailed = snapshot->failed;
  activeCapture_->lifecycleDetached = disposition == A2CaptureTake::Lifecycle;
  activeCapture_->deadlineDetached = disposition == A2CaptureTake::Deadline;
  activeCapture_->singleRig = snapshot->count != 0 &&
      std::all_of(snapshot->blocks.begin(), snapshot->blocks.begin() + snapshot->count,
                  [&](const auto& row) { return row.rigGeneration == activeCapture_->rigGeneration; });
  activeCapture_->timing = std::move(snapshot);
  return std::move(activeCapture_);
}

// Called with rigMutex_ held and audio quiescent at both host lifecycle boundaries.
// Also discard completed, unread windows so they cannot outlive their activation.
void Processor::cancelA2Capture() {
  callbackWindow_.take(true);
  captureExportArmedGeneration_.store(0, std::memory_order_release);
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
  testCaptureWorkerArmed_.store(false, std::memory_order_release);
#endif
  activeCapture_.reset();
}

Processor::GpuStatus Processor::gpuStatus() const {
  std::lock_guard lock(rigMutex_);
  GpuStatus status{.requested = rig_->gpuRequested, .latencySamples = gpuHostLatency()};
  bool bypassedEligible = false;
  for (std::size_t index = 0; index < rig_->blocks.size(); ++index) {
    const auto& block = rig_->blocks[index];
    if (const auto model = std::get_if<ModelAsset>(&block.asset)) {
      if (!block.settings.enabled) {
        bypassedEligible |= (*model)->stage.gpuEligibility() == GpuEligibility::Eligible;
        continue;
      }
      const auto& stage = (*model)->stage;
      const bool isA2 = stage.gpuEligibility() == GpuEligibility::A2;
      auto a2Status = isA2 ? stage.a2Status() : a2::StageStatus{};
      if (isA2 && observeHost_ && !stage.a2Prepared() &&
          (!rig_->gpuRequested || block.waitingForShape() ||
           (block.a2Cells.measured && controlShape()))) {
        const auto cell = block.a2Cells.select(controlShape(), a2Status);
        // In GPU mode keep "waiting" until the worker actually promotes
        // an eligible cell. A known refusal is immediately actionable.
        if (!rig_->gpuRequested || !cell.eligible) a2Status = cell;
      }
      const bool limit = rig_->gpuRequested && !rig_->route && a2LateStops_ >= a2LateLimit;
      const auto failure = limit ? std::string_view("deadline_limit") : block.a2RetryFailure;
      // At the limit a pause no longer helps, so do not name a stop that
      // would otherwise allow a retry. Real faults keep their own reason.
      const bool retryable = a2Status.reason == "deadline_missed" || a2Status.reason == "early_callback" ||
                             a2Status.reason == "delivery_stopped";
      if ((a2Status.reason == "stream_capacity" || a2Status.reason == "waiting_host_shape" ||
           (limit && retryable)) && !failure.empty()) {
        a2Status.reason = failure;
        a2Status.explanation = explainA2Gpu(a2Status.reason);
      }
      if (isA2) status.noteA2(a2Status, index);
      if (!isA2 || (!a2Status.eligible && a2Status.reason.empty()))
        status.noteModel(stage.gpuEligibility(), stage.gpuProblem());
      if (stage.latencySamples() > 0) {
        const auto transport = stage.gpuTransportStatus();
        status.addGpuStage(transport, stage.gpuDelivery(), isA2 ? &a2Status : nullptr);
      } else ++status.cpuStages;
    }
  }
  using pulp::gpu_audio::GpuAudioUnavailableReason;
  const auto forced = pulp::gpu_audio::forced_unavailable_reason();
  if (status.latencySamples == 0) {
    if (rig_->route) status.problem = "Branched rigs use CPU audio";
    else if (status.cpuStages == 0)
      status.problem = bypassedEligible ? "Enable a bypassed A1 WaveNet model"
                                        : gpuEligibilityText(GpuEligibility::Empty);
    else if (!rigPrepared_) status.problem = "Audio processing has not started";
    else if (!supportsGpuHostRate(rigRate_)) status.problem = "GPU audio supports 44.1, 48 and 96 kHz hosts";
    else if (forced == GpuAudioUnavailableReason::ForcedSoftware)
      status.problem = "Only a software GPU adapter is available";
    else if (forced != GpuAudioUnavailableReason::None)
      status.problem = "GPU audio is disabled by configuration";
    else if (status.requested && status.problem.empty()) status.problem = "GPU audio could not start";
  }
  status.available = status.available && !rig_->route && rigPrepared_ && supportsGpuHostRate(rigRate_) &&
      forced == GpuAudioUnavailableReason::None && (!status.requested || status.gpuStages > 0);
  status.dropoutBlocks = gpuProtection_.dropouts.load(std::memory_order_relaxed);
  status.protectedCpuBlocks = gpuProtection_.protectedCpuBlocks.load(std::memory_order_relaxed);
  if (status.dropoutBlocks) {
    status.activeA2GpuStages = 0;
    status.activeGpuStages = status.primingStages = 0;
    status.fallbackStages = status.gpuStages;
    status.available = false;
  }
  return status;
}

void Processor::setGpuRequested(bool requested) {
  std::lock_guard lock(rigMutex_);
  // A direct CPU selection on a tagless project is the first explicit
  // choice. Publish its tag while retaining every existing CPU stage.
  if (rig_->gpuRequested == requested && !rig_->legacyCpuState) return;
  auto replacement = std::make_unique<Rig>(*rig_);
  replacement->gpuRequested = requested;
  replacement->legacyCpuState = false;
  if (rigPrepared_ && !replacement->route && supportsGpuHostRate(rigRate_)) {
    // Retired GPU stages still own their leases until every reader of the old
    // rig has left. Reclaim them before attempting fresh admissions so a
    // released reader cannot leave this control path with undelayed stages.
    const bool heldA2 = requested && !reclaimRetired(true) &&
        std::ranges::any_of(retired_, &Rig::hasA2Gpu);
    beginA2Edit(*replacement);
    for (auto& block : replacement->blocks) {
      // If the timed wait expired, retain an A2 delay reserve so the pending
      // capacity admission survives until the control side can retry it.
      block.a2Delay = heldA2 && block.settings.enabled && block.isA2();
      if (!block.settings.enabled) continue;
      if (const auto model = std::get_if<ModelAsset>(&block.asset)) {
        // Clearing a preference must preserve an existing CPU stage, its DSP
        // history and any provider failure until the next actual preparation.
        if (!requested && (*model)->stage.latencySamples() == 0) continue;
        auto next = std::make_shared<Asset<NamStage>>();
        next->bytes = (*model)->bytes;
        next->stage.load(*next->bytes);
        block.asset = std::move(next);
        prepareBlock(*replacement, block, requested);
      }
    }
  }
  publishRig(std::move(replacement));
  flag_state_dirty();
}

void Processor::prepareBlock(const Rig& owner, Block& block, bool gpuRequested, const Block* previous,
                             bool waitForShape) {
  block.a2RetryFailure = {};
  // Direct edits can start a provider before publishing the replacement.
  // Only fresh host preparation rebuilds the current rig in place.
  if (&owner != rig_.get() && gpuRequested && block.isA2() && !waitForShape) accountA2LateStops();
  const bool closed = gpuRequested && block.isA2() && a2LateStops_ >= a2LateLimit;
  block.a2Observation = waitForShape || closed ? 0 : controlShape();
  if (closed) block.a2RetryFailure = "deadline_limit";
  block.a2Cells = {};
  if (!block.settings.enabled) return;
  const bool atLimit = gpuRequested && block.isA2() && owner.a2AtLimit;
  if (atLimit) {
    // Nothing can start here before the next preparation. Keep a delay that
    // is playing, but never let an edit add one. A bypassed block or a saved
    // chain can still ask for it.
    const auto delayed = [](const Rig& rig) {
      return std::ranges::count_if(rig.blocks, [](const Block& item) { return item.settings.enabled && item.a2Delay; });
    };
    if (delayed(owner) > delayed(*rig_)) block.a2Delay = false;
  }
  const auto rate = ChainRate::processingRate(rigRate_);
  block.eq.reset();
  block.eqHistory.reset();
  if (block.settings.eq != BlockEqSettings{}) {
    auto eq = std::make_shared<BlockEq>(block.settings.eq, rate);
    if (eq->active()) {
      block.eq = std::move(eq);
      block.eqHistory = std::make_shared<BlockEq::History>();
    }
  }
  if (const auto model = std::get_if<ModelAsset>(&block.asset)) {
    auto gpuModel = gpuRequested && supportsGpuHostRate(rigRate_)
        ? std::span<const uint8_t>(*(*model)->bytes) : std::span<const uint8_t>{};
    if (observeHost_ && !gpuModel.empty() && block.isA2()) {
      // A delayed reserve already consumes this rig's latency budget,
      // even before its provider can acquire a lease. Count only siblings.
      block.a2Cells.hasCapacity = owner.hasA2Position(block);
    }
    // Without a delay the stage runs on the CPU, but its host cells are still
    // measured. The editor needs them to offer the GPU switch.
    if (atLimit && !block.a2Delay) gpuModel = {};
    (*model)->a2LateCounted = (*model)->a2Settled = false;
    (*model)->stage.prepare(rate, rigFrames_, block.settings.modelSize, gpuModel, rigRate_,
                            a2::providerConfig, gpuProtection_.dropouts.load(std::memory_order_relaxed) != 0,
                            block.a2Delay, observeHost_ ? a2::ObservedBlock::frames(block.a2Observation) : rigFrames_,
                            observeHost_ ? &block.a2Cells : nullptr);
    block.a2Delay = (*model)->stage.gpuEligibility() == GpuEligibility::A2 &&
                    (*model)->stage.latencySamples() > 0;
    // A fresh delay would suppress whole renders on retained downstream
    // stages. Carry only a playing slot of the same model across a tier edit.
    if (block.a2Delay && previous && previous->settings.enabled && previous->a2Delay &&
        previous->settings.modelSize != block.settings.modelSize) {
      const auto& old = std::get<ModelAsset>(previous->asset);
      if (old->bytes == (*model)->bytes) {
        (*model)->stage.continueA2Tier(old->stage);
        if (previous->settings.eq == block.settings.eq) block.eqHistory = previous->eqHistory;
      }
    }
  } else {
    const auto& ir = std::get<IrAsset>(block.asset);
    ir->stage.prepare(rate, block.settings.stereoIr);
  }
}

void Processor::inheritControlEq(Block& block, const Block& previous) const {
  // The audio reader owns the filter state. Publish new coefficients as for
  // a live EQ gesture, preserving history only on the same side of the NAM.
  block.eq = previous.eq;
  block.eqHistory = previous.eqHistory;
  if (block.settings.eq == previous.settings.eq) return;
  auto eq = std::make_shared<BlockEq>(block.settings.eq, ChainRate::processingRate(rigRate_));
  block.eq = eq->active() ? std::move(eq) : nullptr;
  if (!block.eq) block.eqHistory.reset();
  else if (!block.eqHistory || previous.settings.eq.pre != block.settings.eq.pre)
    block.eqHistory = std::make_shared<BlockEq::History>();
}

void Processor::prepareRestoredRig(Rig& rig, bool preset) {
  const bool gpu = rig.gpuRequested && !rig.route;
  // Match existing slots first. Re-enabling an earlier bypassed model
  // must not consume a later active sibling's delay. An inserted IR can
  // also displace slots, so carry any remaining delays in playback order.
  auto remaining = std::ranges::count_if(rig_->blocks, [](const Block& block) {
    return block.settings.enabled && block.a2Delay;
  });
  if (gpu) {
    for (std::size_t i = 0; i < std::min(rig.blocks.size(), rig_->blocks.size()); ++i) {
      const auto& previous = rig_->blocks[i];
      auto& block = rig.blocks[i];
      if (!previous.a2Delay || !block.isA2()) continue;
      // A remembered bypass no longer owns a playing position.
      if (observeHost_ && block.settings.enabled && !previous.settings.enabled) continue;
      block.a2Delay = true;
      if (block.settings.enabled && previous.settings.enabled) --remaining;
    }
    // Reserve displaced positions before any new stage sees the capacity.
    for (auto& block : rig.blocks) {
      if (!remaining) break;
      if (!block.settings.enabled || block.a2Delay || !block.isA2()) continue;
      block.a2Delay = true;
      --remaining;
    }
  }
  for (std::size_t i = 0; i < rig.blocks.size(); ++i) {
    auto& block = rig.blocks[i];
    // A control-only preset edit keeps the playing slot and its delay.
    // A host restore always starts with fresh histories.
    if (preset && block.settings.enabled && block.a2Delay && i < rig_->blocks.size()) {
      const auto& previous = rig_->blocks[i];
      const auto old = std::get_if<ModelAsset>(&previous.asset);
      auto& model = std::get<ModelAsset>(block.asset);
      // Preset decoding creates new byte buffers. Recover the same slot's
      // immutable identity for this edit and its undo/redo snapshots.
      if (old && previous.settings.modelSize != block.settings.modelSize &&
          *(*old)->bytes == *model->bytes)
        model->bytes = (*old)->bytes;
      // A prepared node can retain its delay and lease after delivery
      // stops. Let the existing reserve and retry path replace that node.
      if (old && previous.lane == block.lane && compatibleControlEdit(previous.settings, block.settings) &&
          !gpuProtection_.dropouts.load(std::memory_order_relaxed) &&
          ((*old)->stage.a2ProviderActive() || (*old)->stage.a2ReserveOnly()) &&
          *(*old)->bytes == *model->bytes) {
        block.asset = *old;
        block.a2RetryFailure = previous.a2RetryFailure;
        block.a2Observation = previous.a2Observation;
        block.a2Cells = previous.a2Cells;
        inheritControlEq(block, previous);
        continue;
      }
    }
    prepareBlock(rig, block, gpu, preset && i < rig_->blocks.size() ? &rig_->blocks[i] : nullptr);
  }
}

void Processor::prepareRig(double rate, int frames, int conversionLatency) {
  captureExportSuspended_.store(true, std::memory_order_release);
  captureExportReadyGeneration_.store(0, std::memory_order_release);
  if (captureExportThread_.joinable()) queueA2CaptureExport(takeA2CaptureImpl(
      true, std::chrono::steady_clock::time_point::max(), 0, A2CaptureTake::Lifecycle));
  std::lock_guard lock(rigMutex_);
  cancelA2Capture();
  observedBlock_.reset();
  a2ParkedAt_.reset();
  a2Callbacks_.store(0);
  lastA2Callback_ = {};
  rig_->captureGeneration = ++captureGeneration_;
  rigRate_ = rate;
  rigFrames_ = frames;
  conversionLatency_ = conversionLatency;
  gpuProtection_.reset();
  deferredA2_.reset();
  reclaimRetired(false);
  a2LateStops_ = 0;
  rig_->a2AtLimit = false;
  // A fresh host preparation has no playing positions to preserve.
  for (auto& block : rig_->blocks) block.a2Delay = false;
  for (auto& block : rig_->blocks)
    prepareBlock(*rig_, block, rig_->gpuRequested && !rig_->route);
  rig_->updateGpuDelay();
  rigPrepared_ = true;
  captureExportSuspended_.store(false, std::memory_order_release);
  scheduleA2Observation();
  updateTail();
  updateLatency();
}

Processor::BlockNames Processor::blockNames(std::size_t index) const {
  std::lock_guard lock(rigMutex_);
  return index < rig_->blocks.size() ? rig_->blocks[index].names : BlockNames{};
}

ChainLane Processor::blockLane(std::size_t index) const {
  std::lock_guard lock(rigMutex_);
  return index < rig_->blocks.size() ? rig_->blocks[index].lane : ChainLane::left;
}

ChainRouting Processor::chainRouting() const {
  std::lock_guard lock(rigMutex_);
  return {rig_->route != 0, (rig_->route & mergeRoute) != 0};
}

std::optional<Processor::CatalogReplaceTarget> Processor::catalogReplaceTarget(std::size_t index) const {
  std::lock_guard lock(rigMutex_);
  if (index >= rig_->blocks.size()) return {};
  return CatalogReplaceTarget{index, std::visit([](const auto& asset) -> std::weak_ptr<const void> {
    return asset->identity;
  }, rig_->blocks[index].asset)};
}

void Processor::installBlock(BlockAsset asset, bool append,
                             const std::optional<CatalogReplaceTarget>& replace, BlockNames names,
                             float initialModelSize) {
  std::lock_guard lock(rigMutex_);
  if (replace) {
    const auto target = replace->identity.lock();
    if (!target || replace->index >= rig_->blocks.size() ||
        !std::visit([&](const auto& current) { return current->identity == target; },
                    rig_->blocks[replace->index].asset)) {
      throw std::runtime_error("The selected block changed during the download");
    }
  }

  auto rig = std::make_unique<Rig>(*rig_);
  Block block{.asset = std::move(asset),
              .names = {cleanBlockName(std::move(names.tone)), cleanBlockName(std::move(names.model)),
                        isArtworkUrl(names.artwork) ? std::move(names.artwork) : std::string{},
                        std::max(0, names.toneId), std::max(0, names.modelId),
                        std::clamp(names.modelPage, 1, 100000), names.hasOtherModels,
                        cleanBlockName(std::move(names.gear)), std::max(0, names.modelPosition),
                        std::max(0, names.modelCount)}};
  block.settings.modelSize = initialModelSize;
  block.settings.normalizeModel = std::holds_alternative<ModelAsset>(block.asset);
  auto destination = rig->blocks.end();
  if (replace) {
    destination = rig->blocks.begin() + replace->index;
  } else if (!append) {
    destination = std::find_if(rig->blocks.begin(), rig->blocks.end(),
        [&](const Block& item) { return item.asset.index() == block.asset.index(); });
  }
  beginA2Edit(*rig);
  if (destination != rig->blocks.end()) {
    block.lane = destination->lane;
    const auto& previous = destination->settings;
    if (destination->asset.index() == block.asset.index()) {
      block.settings = previous;
      const auto previousModel = std::get_if<ModelAsset>(&destination->asset);
      const auto replacementModel = std::get_if<ModelAsset>(&block.asset);
      if (previousModel && replacementModel) {
        block.a2Delay = destination->a2Delay && block.isA2();
        const auto previousTier = (*previousModel)->stage.tierOptions(previous.modelSize);
        const auto replacementTier = (*replacementModel)->stage.tierOptions(previous.modelSize);
        if (previousTier && replacementTier && previousTier->a2 == replacementTier->a2) {
          if (previousTier->low()) block.settings.modelSize = replacementTier->sizeFor(false);
          if (previousTier->high()) block.settings.modelSize = replacementTier->sizeFor(true);
        }
      }
    } else {
      // Tier, normalization, stereo routing and default mix are asset-specific.
      block.settings.input = previous.input;
      block.settings.output = previous.output;
      block.settings.enabled = previous.enabled;
    }
  }
  if (append && destination == rig->blocks.end())
    block.lane = ChainRouting{rig->route != 0, (rig->route & mergeRoute) != 0}.appendLane();
  if (destination != rig->blocks.end()) {
    *destination = std::move(block);
  } else if (!append && std::holds_alternative<ModelAsset>(block.asset)) {
    destination = rig->blocks.insert(rig->blocks.begin(), std::move(block));
  } else {
    destination = rig->blocks.insert(rig->blocks.end(), std::move(block));
  }
  if (rigPrepared_) prepareBlock(*rig, *destination, rig->gpuRequested && !rig->route);
  publishRig(std::move(rig), RigChange::edit);
  flag_state_dirty();
}

void Processor::loadAsset(std::vector<uint8_t> bytes, bool isModel, bool append,
                          std::optional<CatalogReplaceTarget> replace, BlockNames names) {
  if (isModel) {
    auto asset = std::make_shared<Asset<NamStage>>();
    asset->bytes = std::make_shared<const std::vector<uint8_t>>(std::move(bytes));
    asset->stage.load(*asset->bytes);
    pulp::state::PropertiesFile preferences;
    const auto options = asset->stage.tierOptions(0.0f);
    const bool full = options && options->a2 && !preferencesPath_.empty() &&
                      preferences.load(preferencesPath_) && preferences.get_bool(fullNamTierPreference).value_or(false);
    installBlock(std::move(asset), append, replace, std::move(names), options ? options->sizeFor(full) : 0.0f);
  } else {
    auto asset = std::make_shared<Asset<CabinetStage>>();
    asset->bytes = std::make_shared<const std::vector<uint8_t>>(std::move(bytes));
    asset->stage.load(*asset->bytes);
    installBlock(std::move(asset), append, replace, std::move(names));
  }
}

void Processor::loadModel(const std::filesystem::path& file, bool append) {
  loadAsset(readAsset(file, modelLimit), true, append, {}, {localBlockName(file), {}});
}

void Processor::loadCabinet(const std::filesystem::path& file, bool append) {
  loadAsset(readAsset(file, cabinetLimit), false, append, {}, {localBlockName(file), {}});
}

void Processor::loadCatalogAsset(std::vector<uint8_t> bytes, bool isModel, bool append,
                                 std::optional<CatalogReplaceTarget> replace, BlockNames names) {
  if (bytes.empty() || bytes.size() > (isModel ? modelLimit : cabinetLimit))
    throw std::runtime_error("Invalid catalog asset size");
  loadAsset(std::move(bytes), isModel, append, std::move(replace), std::move(names));
}

void Processor::clearBlocks() {
  std::lock_guard lock(rigMutex_);
  if (rig_->blocks.empty()) return;
  auto empty = std::make_unique<Rig>();
  empty->gpuRequested = rig_->gpuRequested;
  empty->legacyCpuState = rig_->legacyCpuState;
  publishRig(std::move(empty), RigChange::edit);
  flag_state_dirty();
}

bool Processor::removeLastBlock() {
  std::lock_guard lock(rigMutex_);
  return !rig_->blocks.empty() && removeBlockLocked(rig_->blocks.size() - 1);
}

bool Processor::removeBlock(std::size_t index) {
  std::lock_guard lock(rigMutex_);
  return removeBlockLocked(index);
}

bool Processor::removeBlockLocked(std::size_t index) {
  if (index >= rig_->blocks.size()) return false;
  auto rig = std::make_unique<Rig>(*rig_);
  beginA2Edit(*rig);
  rig->blocks.erase(rig->blocks.begin() + index);
  publishRig(std::move(rig), RigChange::edit);
  flag_state_dirty();
  return true;
}

bool Processor::moveBlock(std::size_t from, std::size_t to) {
  std::lock_guard lock(rigMutex_);
  if (from >= rig_->blocks.size() || to >= rig_->blocks.size() || from == to) return false;
  auto rig = std::make_unique<Rig>(*rig_);
  beginA2Edit(*rig);
  const auto first = rig->blocks.begin();
  first[from].lane = first[to].lane;
  if (from < to)
    std::rotate(first + from, first + from + 1, first + to + 1);
  else
    std::rotate(first + to, first + from, first + from + 1);
  publishRig(std::move(rig), RigChange::edit);
  flag_state_dirty();
  return true;
}

bool Processor::createMerge(std::size_t after) {
  std::lock_guard lock(rigMutex_);
  if (!rig_->route || (rig_->route & mergeRoute) || after >= rig_->blocks.size()) return false;
  const auto home = rig_->blocks[after].lane;
  if (home != ChainLane::left && home != ChainLane::right) return false;
  auto rig = std::make_unique<Rig>(*rig_);
  for (auto it = rig->blocks.begin() + after + 1; it != rig->blocks.end(); ++it)
    if (it->lane == home) it->lane = ChainLane::tail;
  rig->route |= mergeRoute;
  if (home == ChainLane::right) rig->route |= mergeFromRightRoute;
  publishRig(std::move(rig), RigChange::edit);
  flag_state_dirty();
  return true;
}

bool Processor::removeMerge() {
  std::lock_guard lock(rigMutex_);
  if (!(rig_->route & mergeRoute)) return false;
  auto rig = std::make_unique<Rig>(*rig_);
  const auto home = (rig->route & mergeFromRightRoute) ? ChainLane::right : ChainLane::left;
  const auto tail = std::stable_partition(rig->blocks.begin(), rig->blocks.end(),
      [](const Block& block) { return block.lane != ChainLane::tail; });
  for (auto it = tail; it != rig->blocks.end(); ++it) it->lane = home;
  rig->route &= ~(mergeRoute | mergeFromRightRoute);
  publishRig(std::move(rig), RigChange::edit);
  flag_state_dirty();
  return true;
}

std::optional<Processor::MergeAlignment> Processor::mergeAlignment() const {
  std::lock_guard lock(rigMutex_);
  if (!(rig_->route & mergeRoute)) return {};
  return MergeAlignment{(rig_->route & alignRoute) != 0, rig_->mergeOffset};
}

bool Processor::setMergeAlignment(MergeAlignment alignment) {
  std::lock_guard lock(rigMutex_);
  if (!(rig_->route & mergeRoute) || !(alignment.offset >= 0 && alignment.offset <= 1)) return false;
  const bool enabled = (rig_->route & alignRoute) != 0;
  if (enabled == alignment.enabled && rig_->mergeOffset == alignment.offset) return false;
  auto rig = std::make_unique<Rig>(*rig_);
  rig->route = (rig->route & ~alignRoute) | (alignment.enabled ? alignRoute : 0u);
  rig->mergeOffset = alignment.offset;
  publishRig(std::move(rig), RigChange::edit,
             enabled == alignment.enabled ? std::optional{HistoryKey{maxBlocks, 0}} : std::nullopt);
  flag_state_dirty();
  return true;
}

std::array<bool, 2> Processor::lanePolarity() const {
  std::lock_guard lock(rigMutex_);
  return {(rig_->route & invertLeftRoute) != 0, (rig_->route & invertRightRoute) != 0};
}

bool Processor::setLanePolarity(std::size_t channel, bool inverted) {
  std::lock_guard lock(rigMutex_);
  constexpr std::array flags{invertLeftRoute, invertRightRoute};
  if (!rig_->route || channel >= flags.size()) return false;
  const auto flag = flags[channel];
  if (((rig_->route & flag) != 0) == inverted) return false;
  auto rig = std::make_unique<Rig>(*rig_);
  rig->route = (rig->route & ~flag) | (inverted ? flag : 0u);
  publishRig(std::move(rig), RigChange::edit);
  flag_state_dirty();
  return true;
}

LanePan Processor::lanePan() const {
  std::lock_guard lock(rigMutex_);
  return rig_->pan;
}

bool Processor::setLanePan(LanePan pan) {
  std::lock_guard lock(rigMutex_);
  if (!rig_->route || pan == rig_->pan ||
      !std::ranges::all_of(pan.position, [](float value) { return value >= 0 && value <= 1; }))
    return false;
  auto rig = std::make_unique<Rig>(*rig_);
  std::optional<HistoryKey> key;
  if (pan.linked == rig->pan.linked) {
    const bool leftChanged = pan.position[0] != rig->pan.position[0];
    const bool rightChanged = pan.position[1] != rig->pan.position[1];
    if (pan.linked) key = HistoryKey{maxBlocks, 1};
    else if (leftChanged != rightChanged) key = HistoryKey{maxBlocks, leftChanged ? 2u : 3u};
  }
  rig->pan = pan;
  publishRig(std::move(rig), RigChange::edit, key);
  flag_state_dirty();
  return true;
}

bool Processor::lanePanAvailable() const {
  std::lock_guard lock(rigMutex_);
  return rig_->route && !rig_->tailHasNam && supportsStereoOutput();
}

bool Processor::swapStereoLanes() {
  std::lock_guard lock(rigMutex_);
  if (!rig_->route) return false;
  auto rig = std::make_unique<Rig>(*rig_);
  for (auto& block : rig->blocks) {
    if (block.lane == ChainLane::left) block.lane = ChainLane::right;
    else if (block.lane == ChainLane::right) block.lane = ChainLane::left;
  }
  const bool invertLeft = (rig->route & invertLeftRoute) != 0;
  const bool invertRight = (rig->route & invertRightRoute) != 0;
  if (invertLeft != invertRight) rig->route ^= invertLeftRoute | invertRightRoute;
  rig->route ^= branchFromRightRoute;
  if (rig->route & mergeRoute) rig->route ^= mergeFromRightRoute;
  publishRig(std::move(rig), RigChange::routing);
  flag_state_dirty();
  return true;
}

std::optional<Processor::HistoryKey> Processor::continuousEditKey(
    std::size_t index, const BlockSettings& before, const BlockSettings& after) {
  constexpr float BlockSettings::* controls[] = {
      &BlockSettings::input, &BlockSettings::output, &BlockSettings::mix};
  for (std::size_t i = 0; i < std::size(controls); ++i) {
    auto edited = before;
    edited.*controls[i] = after.*controls[i];
    if (edited == after) return HistoryKey{index, i};
  }
  for (std::size_t i = 0; i < before.eq.bands.size(); ++i) {
    auto edited = before;
    edited.eq.bands[i] = after.eq.bands[i];
    if (edited == after) return HistoryKey{index, std::size(controls) + i};
  }
  return {};
}

Processor::ChainSnapshot Processor::captureChain() const {
  ChainSnapshot snapshot{.route = rig_->route, .mergeOffset = rig_->mergeOffset, .pan = rig_->pan};
  snapshot.hasA2DelayMap = rigPrepared_ && rig_->gpuRequested && !rig_->route && supportsGpuHostRate(rigRate_);
  snapshot.blocks.reserve(rig_->blocks.size());
  for (const auto& block : rig_->blocks) {
    const auto bytes = std::visit([](const auto& asset) { return asset->bytes; }, block.asset);
    snapshot.blocks.push_back({bytes, block.settings, block.names,
                               std::holds_alternative<ModelAsset>(block.asset), block.lane, block.a2Delay});
  }
  return snapshot;
}

void Processor::retainHistory(std::vector<ChainSnapshot>& history, ChainSnapshot snapshot) {
  constexpr std::size_t maxEntries = 64;
  history.push_back(std::move(snapshot));
  // Asset bytes are shared across entries. Bound unique retained audio data as well as count.
  std::vector<const std::vector<uint8_t>*> seen;
  std::size_t total = 0;
  std::size_t count = 0;
  for (auto it = history.rbegin(); it != history.rend() && count < maxEntries; ++it) {
    for (const auto& block : it->blocks) {
      const auto* bytes = block.bytes.get();
      if (std::find(seen.begin(), seen.end(), bytes) == seen.end()) {
        seen.push_back(bytes);
        total += bytes->size();
      }
    }
    if (total > rigLimit * 2) break;
    ++count;
  }
  history.erase(history.begin(), history.end() - count);
}

std::pair<bool, bool> Processor::historyAvailability() const {
  std::lock_guard lock(rigMutex_);
  return {!undo_.empty(), !redo_.empty()};
}

bool Processor::undoChain() { return stepHistory(false); }
bool Processor::redoChain() { return stepHistory(true); }

bool Processor::stepHistory(bool redo) {
  std::lock_guard lock(rigMutex_);
  auto& source = redo ? redo_ : undo_;
  auto& destination = redo ? undo_ : redo_;
  if (source.empty()) return false;

  const auto& snapshot = source.back();
  auto next = std::make_unique<Rig>();
  // At the late limit the saved delays are out of date. Only the positions
  // which are delayed now can stay so.
  beginA2Edit(*next);
  const bool hasDelayMap = snapshot.hasA2DelayMap && !next->a2AtLimit;
  next->gpuRequested = rig_->gpuRequested;
  next->legacyCpuState = rig_->legacyCpuState;
  next->route = snapshot.route;
  next->mergeOffset = snapshot.mergeOffset;
  next->pan = snapshot.pan;
  next->blocks.reserve(snapshot.blocks.size());
  const bool gpu = next->gpuRequested && !next->route;
  const auto restoreBlock = [&](const SavedBlock& saved) {
    const auto load = [&]<typename Stage>() -> BlockAsset {
      auto asset = std::make_shared<Asset<Stage>>();
      asset->bytes = saved.bytes;
      asset->stage.load(*asset->bytes);
      asset->startupFrames = 0;
      return asset;
    };
    Block block{saved.model ? load.template operator()<NamStage>() : load.template operator()<CabinetStage>(),
                saved.settings, saved.names};
    block.lane = saved.lane;
    block.a2Delay = gpu && hasDelayMap && saved.a2Delay && block.isA2();
    return block;
  };
  std::bitset<maxBlocks> reused;
  std::bitset<maxBlocks> needsPreparation;
  for (std::size_t index = 0; index < snapshot.blocks.size(); ++index) {
    const auto& saved = snapshot.blocks[index];
    const auto unchanged = std::find_if(rig_->blocks.begin(), rig_->blocks.end(), [&](const Block& block) {
      if (reused[&block - rig_->blocks.data()]) return false;
      const bool exact = block.settings == saved.settings;
      const bool compatible = gpu && block.a2Delay && block.settings.enabled && index < rig_->blocks.size() &&
          &block == &rig_->blocks[index] && compatibleControlEdit(block.settings, saved.settings);
      return next->route == rig_->route && (exact || compatible) && block.lane == saved.lane &&
             (!hasDelayMap || !gpu || block.a2Delay == saved.a2Delay) &&
             std::visit([&](const auto& asset) { return asset->bytes == saved.bytes; }, block.asset);
    });
    if (unchanged != rig_->blocks.end()) {
      reused.set(unchanged - rig_->blocks.begin());
      next->blocks.push_back(*unchanged);
      next->blocks.back().settings = saved.settings;
      next->blocks.back().names = saved.names;
      if (unchanged->settings.eq != saved.settings.eq)
        inheritControlEq(next->blocks.back(), *unchanged);
      continue;
    }
    next->blocks.push_back(restoreBlock(saved));
    needsPreparation.set(index, rigPrepared_);
  }
  // Resolve the entire missing map before prepareBlock counts siblings.
  // A reused delayed stage already owns its position, even after a move.
  const auto delayed = [](const Block& block) {
    return block.settings.enabled && block.a2Delay && block.isA2();
  };
  if (gpu && rigPrepared_ && !hasDelayMap) {
    std::bitset<maxBlocks> positions;
    for (std::size_t i = 0; i < rig_->blocks.size(); ++i)
      positions.set(i, delayed(rig_->blocks[i]));
    auto unmatched = positions & ~reused;
    std::bitset<maxBlocks> candidates;
    const auto reserve = [&](std::size_t index) {
      auto& block = next->blocks[index];
      if (!needsPreparation[index]) {
        // Never prepare a shared, previously undelayed CPU stage in place.
        block = restoreBlock(snapshot.blocks[index]);
        needsPreparation.set(index);
      }
      block.a2Delay = true;
      candidates.reset(index);
    };
    // Match each shared asset once, including tier changes that need fresh DSP.
    for (std::size_t index = 0; index < next->blocks.size(); ++index) {
      const auto& block = next->blocks[index];
      if (!block.settings.enabled || block.a2Delay || !block.isA2()) continue;
      if (next->a2AtLimit && !needsPreparation[index]) continue; // plays on without a delay
      candidates.set(index);
      for (std::size_t previous = 0; previous < rig_->blocks.size(); ++previous) {
        const auto& old = rig_->blocks[previous];
        if (!unmatched[previous] || old.lane != block.lane ||
            std::get<ModelAsset>(old.asset)->bytes != snapshot.blocks[index].bytes) continue;
        reserve(index);
        unmatched.reset(previous);
        break;
      }
    }
    // Keep unmatched slots in place first. If displaced, prefer another
    // originally delayed position before falling back to chain order.
    auto remaining = unmatched.count();
    for (const auto& slots : {unmatched, positions, candidates}) {
      for (std::size_t i = 0; remaining && i < next->blocks.size(); ++i) {
        if (!slots[i] || !candidates[i]) continue;
        reserve(i);
        --remaining;
      }
    }
  }
  for (std::size_t index = 0; index < next->blocks.size(); ++index) {
    if (!needsPreparation[index]) continue;
    auto& block = next->blocks[index];
    const bool a2 = gpu && block.isA2();
    // A saved CPU-only A2 must not take a free slot ahead of a later owner.
    const bool savedCpu = a2 && hasDelayMap && !snapshot.blocks[index].a2Delay;
    // Without host observation prepareBlock checks leases only, missing CPU reserves.
    const bool full = a2 && !observeHost_ && !block.a2Delay &&
        std::ranges::count_if(next->blocks, delayed) >= a2::a2TimingLaneCapacity;
    prepareBlock(*next, block, gpu && !savedCpu && !full,
                 index < rig_->blocks.size() ? &rig_->blocks[index] : nullptr);
  }
  retainHistory(destination, captureChain());
  publishRig(std::move(next), RigChange::history);
  source.pop_back();
  flag_state_dirty();
  return true;
}

std::size_t Processor::blockCount() const {
  std::lock_guard lock(rigMutex_);
  return rig_->blocks.size();
}

uint64_t Processor::restoreGeneration() const {
  std::lock_guard lock(rigMutex_);
  return rig_->restoreGeneration;
}

std::optional<BlockSettings> Processor::blockSettings(std::size_t index) const {
  std::lock_guard lock(rigMutex_);
  if (index >= rig_->blocks.size()) return std::nullopt;
  const auto& block = rig_->blocks[index];
  auto settings = block.settings;
  if (settings.mix < 0.0f) {
    const auto ir = std::get_if<IrAsset>(&block.asset);
    settings.mix = ir ? (*ir)->stage.defaultMix() : 1.0f;
  }
  return settings;
}

bool Processor::blockIsModel(std::size_t index) const {
  std::lock_guard lock(rigMutex_);
  return index < rig_->blocks.size() && std::holds_alternative<ModelAsset>(rig_->blocks[index].asset);
}

std::optional<NamTierOptions> Processor::blockTierOptions(
    std::size_t index, std::weak_ptr<const void>* displayedModel) const {
  std::lock_guard lock(rigMutex_);
  if (displayedModel) displayedModel->reset();
  if (index >= rig_->blocks.size()) return std::nullopt;
  const auto& block = rig_->blocks[index];
  const auto model = std::get_if<ModelAsset>(&block.asset);
  if (!model) return std::nullopt;
  if (displayedModel) *displayedModel = (*model)->identity;
  return (*model)->stage.tierOptions(block.settings.modelSize);
}

bool Processor::setBlockTier(const CatalogReplaceTarget& target, uint64_t expectedRestoreGeneration,
                             bool high) {
  std::lock_guard lock(rigMutex_);
  // Check the model that supplied the labels and mutate only its size in one
  // critical section. The public settings snapshot resolves automatic mix.
  if (expectedRestoreGeneration != rig_->restoreGeneration || target.index >= rig_->blocks.size())
    return false;
  const auto& block = rig_->blocks[target.index];
  const auto model = std::get_if<ModelAsset>(&block.asset);
  if (!model || target.identity.lock() != (*model)->identity) return false;
  auto settings = block.settings;
  const auto tiers = (*model)->stage.tierOptions(settings.modelSize);
  if (!tiers || !tiers->selectable) return false;
  settings.modelSize = tiers->sizeFor(high);
  return setBlockSettingsLocked(target.index, settings);
}

bool Processor::blockHasStereoIr(std::size_t index) const {
  std::lock_guard lock(rigMutex_);
  if (index >= rig_->blocks.size()) return false;
  const auto ir = std::get_if<IrAsset>(&rig_->blocks[index].asset);
  return ir && (*ir)->stage.hasStereoKernel();
}

bool Processor::setBlockSettings(std::size_t index, BlockSettings settings,
                                 std::optional<uint64_t> expectedRestoreGeneration) {
  std::lock_guard lock(rigMutex_);
  // A host restore may have overtaken a click on the previous tier labels.
  if (expectedRestoreGeneration && *expectedRestoreGeneration != rig_->restoreGeneration) return false;
  return setBlockSettingsLocked(index, settings);
}

bool Processor::setBlockSettingsLocked(std::size_t index, BlockSettings settings) {
  if (index >= rig_->blocks.size() || !validBlockSettings(settings)) return false;
  const auto& current = rig_->blocks[index];
  const auto model = std::get_if<ModelAsset>(&current.asset);
  if (!model && (settings.modelSize != 0.0f || settings.normalizeModel)) return false;
  if (model && !settings.stereoIr) return false;
  if (current.settings == settings) return true;
  auto rig = std::make_unique<Rig>(*rig_);
  beginA2Edit(*rig);
  auto& block = rig->blocks[index];
  block.settings = settings;
  const bool tierChanged = model && (*model)->stage.hasTiers() &&
      current.settings.modelSize != settings.modelSize;
  const bool irRoutingChanged = current.settings.stereoIr != settings.stereoIr;
  const bool releaseA2 = current.settings.enabled && !settings.enabled && current.a2Delay;
  if (releaseA2 || (settings.enabled && (!current.settings.enabled || tierChanged || irRoutingChanged))) {
    // Start with fresh DSP history after a bypass, tier, or IR routing change. The audio
    // reader may still be using the previous asset until publication.
    block.asset = std::visit([](const auto& asset) -> BlockAsset {
      auto next = std::make_shared<typename std::decay_t<decltype(asset)>::element_type>();
      next->bytes = asset->bytes;
      next->stage.load(*next->bytes);
      return next;
    }, current.asset);
    if (rigPrepared_) prepareBlock(*rig, block, rig->gpuRequested && !rig->route, &current);
  } else if (rigPrepared_ && settings.enabled && current.settings.eq != settings.eq) {
    inheritControlEq(block, current);
  }
  auto before = current.settings;
  if (before.mix < 0.0f) {
    const auto ir = std::get_if<IrAsset>(&current.asset);
    const float defaultMix = ir ? (*ir)->stage.defaultMix() : 1.0f;
    if (settings.mix == defaultMix) before.mix = defaultMix;
  }
  publishRig(std::move(rig), RigChange::edit, continuousEditKey(index, before, settings));
  flag_state_dirty();
  return true;
}

void Processor::renderSerial(const Rig& rig, std::span<float> primary, std::span<float> secondary,
                             float targetDb, bool meterAudio, std::optional<ChainLane> lane,
                             bool stereoOpened) {
  const auto frames = primary.size();
  const bool stereo = !secondary.empty();
  std::size_t padding = 0;
  const auto spectrumSelection = blockSpectrum_.selection();
  for (std::size_t index = 0; index < rig.blocks.size(); ++index) {
    const auto& block = rig.blocks[index];
    if (!block.settings.enabled || (lane && block.lane != *lane)) continue;
    const bool metered = meterAudio && blockMeterRequested(index);
    const auto firstSample = padding;
    auto& startupFrames = std::visit([](const auto& asset) -> std::size_t& {
      return asset->startupFrames;
    }, block.asset);
    // A live edit inherits the asset's audio-thread history. GPU playback retains
    // its existing delay alignment and never mixes in an undelayed restore tap.
    if (useSerialGpuStartup(rig)) startupFrames = restoreGainFrames;
    const auto smoothStartup = [&](float& value, float start, float target,
                                   std::size_t frame, std::size_t length) {
      if (startupFrames + frame - firstSample + 1 >= length) return target;
      return value += (target - start) / static_cast<float>(length);
    };
    const auto startupGain = [&](float target, std::size_t frame) {
      const auto played = startupFrames + frame - firstSample + 1;
      if (played >= restoreGainFrames) return target;
      return std::lerp(1.0f, target, static_cast<float>(played) / restoreGainFrames);
    };
    float inPeak = 0;
    if (metered) {
      inPeak = peakOf(primary.data() + firstSample, frames - firstSample);
      if (stereoOpened)
        inPeak = std::max(inPeak, peakOf(secondary.data() + firstSample, frames - firstSample));
    }
    const float mix = block.settings.mix;
    // The dry tap precedes input gain and both EQ positions.
    auto* eq = block.eqHistory.get();
    // Only the audio reader mutates filter history. A rig edit publishes coefficients.
    if (eq) eq->retune(*block.eq);
    auto* preEq = block.settings.eq.pre ? eq : nullptr;
    auto* postEq = block.settings.eq.pre ? nullptr : eq;
    float filteredInputPeak = 0;
    const auto drive = [&](float dry, std::size_t channel, std::size_t frame) {
      const float input = dry * startupGain(block.inputGain, frame);
      if (!preEq) return input;
      const float filtered = preEq->process(input, channel);
      if (metered) filteredInputPeak = std::max(filteredInputPeak, std::abs(filtered));
      return filtered;
    };
    const auto filterWet = [&](float wet, std::size_t channel) {
      return postEq ? postEq->process(wet, channel) : wet;
    };
    if (const auto model = std::get_if<ModelAsset>(&block.asset)) {
      auto& nam = (*model)->stage;
      if (!nam.active()) continue;
      const float wetMix = mix < 0.0f ? 1.0f : mix;
      const float normalization = block.settings.normalizeModel ? nam.normalizationGain(targetDb) : 1.0f;
      const auto upstreamPadding = padding;
      // A delayed GPU stage has no output history during startup. Wait for
      // real input before advancing each downstream stage's prewarmed state.
      padding += std::min(nam.startupPadding(), frames - padding);
      for (std::size_t offset = upstreamPadding; offset < frames; offset += nam.chunkSize()) {
        const auto count = std::min(nam.chunkSize(), frames - offset);
        for (std::size_t i = 0; i < count; ++i)
          nam.input()[i] = drive(primary[offset + i], 0, offset + i);
        const auto* samples = nam.process(count, gpuProtection_, frames - offset);
        for (std::size_t i = 0; i < count; ++i) {
          auto& dry = primary[offset + i];
          const auto frame = offset + i;
          const float normalGain = smoothStartup((*model)->startupNormalization, 1.0f,
                                                 normalization, frame, restoreGainFrames);
          const float wet = static_cast<float>(samples[i]) * normalGain;
          const float filtered = offset + i < padding ? wet : filterWet(wet, 0);
          const float fade = smoothStartup((*model)->startupWet, 0.0f, 1.0f, frame, restoreWetFrames);
          const float blend = wetMix * fade;
          const float gain = smoothStartup((*model)->startupOutputGain, 1.0f,
                                           block.outputGain, frame, restoreGainFrames);
          const float outGain = fade == 1.0f ? gain : 1.0f + (gain - 1.0f) * fade;
          dry = (nam.delayDry(dry) * (1.0f - blend) + filtered * blend) * outGain;
        }
      }
    } else {
      const auto& ir = std::get<IrAsset>(block.asset);
      if (!ir->stage.active()) continue;
      const bool opensStereo = stereo && !stereoOpened && ir.get() == rig.stereoStartIr;
      const float wetMix = mix < 0.0f ? ir->stage.defaultMix() : mix;
      for (std::size_t i = padding; i < frames; ++i) {
        const float fade = smoothStartup(ir->startupWet, 0.0f, 1.0f, i, restoreWetFrames);
        const float blend = wetMix * fade;
        const float gain = smoothStartup(ir->startupOutputGain, 1.0f,
                                         block.outputGain, i, restoreGainFrames);
        const float outGain = fade == 1.0f ? gain : 1.0f + (gain - 1.0f) * fade;
        const float dry = primary[i];
        const float wet = filterWet(ir->stage.processWet(drive(dry, 0, i)), 0);
        primary[i] = (dry * (1.0f - blend) + wet * blend) * outGain;
        if (opensStereo || stereoOpened) {
          const float rightDry = opensStereo ? dry : secondary[i];
          const float rightWet = filterWet(ir->stage.processWet(drive(rightDry, 1, i), 1), 1);
          secondary[i] = (rightDry * (1.0f - blend) + rightWet * blend) * outGain;
        }
      }
      stereoOpened = stereoOpened || opensStereo;
    }
    startupFrames = std::min(restoreGainFrames, startupFrames + frames - firstSample);
    if (BlockSpectrum::selected(spectrumSelection, index)) {
      for (std::size_t i = padding; i < frames; ++i)
        blockSpectrum_.capture(spectrumSelection, primary[i],
                               stereoOpened ? secondary[i] : primary[i]);
    }
    if (metered) {
      float outPeak = peakOf(primary.data() + padding, frames - padding);
      if (stereoOpened)
        outPeak = std::max(outPeak, peakOf(secondary.data() + padding, frames - padding));
      publishBlockPeaks(index, {preEq ? filteredInputPeak : inPeak * block.inputGain, outPeak});
    }
  }
  std::fill_n(primary.begin(), padding, 0.0f);
  if (stereo) std::fill_n(secondary.begin(), padding, 0.0f);
}

void Processor::savePreset(const std::filesystem::path& file) const {
  PresetValues values{};
  for (std::size_t i = 0; i < controls.size(); ++i)
    values[i] = state().get_value(controls[i].id);
  std::size_t count = loudnessControlCount;
  for (std::size_t i = loudnessControlCount; i < controls.size(); ++i) {
    if (values[i] != controls[i].initial) {
      if (i < toneControlCount) count = toneControlCount;
      else if (i < toneControlCount + spreadControlCount) count = toneControlCount + spreadControlCount;
      else if (i < imageControlCount) count = imageControlCount;
      else count = controls.size();
    }
  }
  const auto& tag = count == controls.size() ? presetTag :
      count == imageControlCount ? imagePresetTag :
      count == toneControlCount + spreadControlCount ? spreadPresetTag :
      count == toneControlCount ? tonePresetTag : loudnessPresetTag;
  std::vector<uint8_t> header(tag.begin(), tag.end());
  for (std::size_t i = 0; i < count; ++i)
    appendU32(header, std::bit_cast<uint32_t>(values[i]));
  const auto rig = serialize_plugin_state();
  if (!pulp::audio::write_file_atomically(file.string(), pulp::audio::WavReplace::Replace,
      [&](std::ostream& stream) {
        stream.write(reinterpret_cast<const char*>(header.data()), header.size());
        return static_cast<bool>(stream.write(reinterpret_cast<const char*>(rig.data()), rig.size()));
      })) {
    throw std::runtime_error("Could not save the rig preset");
  }
}

PresetValues Processor::loadPreset(const std::filesystem::path& file) {
  constexpr auto payloadOverhead = presetTag.size() + stateTag.size() + 2 * sizeof(uint32_t);
  constexpr auto currentOverhead = payloadOverhead + controls.size() * sizeof(uint32_t);
  constexpr auto oldOverhead = payloadOverhead + 2 * sizeof(uint32_t);
  const auto bytes = readAsset(file, rigLimit + currentOverhead + 2 * sizeof(uint32_t) +
      maxBlocks * (blockOverhead + 1) + gpuStateTag.size() + namesOverhead);
  const bool old = bytes.size() >= oldOverhead &&
      std::equal(oldPresetTag.begin(), oldPresetTag.end(), bytes.begin());
  constexpr auto gateControlCount = 7;
  const bool gate = bytes.size() >= payloadOverhead + gateControlCount * sizeof(uint32_t) &&
      std::equal(gatePresetTag.begin(), gatePresetTag.end(), bytes.begin());
  const bool loudness = bytes.size() >= payloadOverhead + loudnessControlCount * sizeof(uint32_t) &&
      std::equal(loudnessPresetTag.begin(), loudnessPresetTag.end(), bytes.begin());
  const bool tone = bytes.size() >= payloadOverhead + toneControlCount * sizeof(uint32_t) &&
      std::equal(tonePresetTag.begin(), tonePresetTag.end(), bytes.begin());
  constexpr auto spreadControls = toneControlCount + spreadControlCount;
  const bool spread = bytes.size() >= payloadOverhead + spreadControls * sizeof(uint32_t) &&
      std::equal(spreadPresetTag.begin(), spreadPresetTag.end(), bytes.begin());
  const bool image = bytes.size() >= payloadOverhead + imageControlCount * sizeof(uint32_t) &&
      std::equal(imagePresetTag.begin(), imagePresetTag.end(), bytes.begin());
  if (!old && !gate && !loudness && !tone && !spread && !image &&
      (bytes.size() < currentOverhead || !std::equal(presetTag.begin(), presetTag.end(), bytes.begin())))
    throw std::runtime_error("Invalid native rig preset");
  std::size_t storedControls = controls.size();
  if (old) storedControls = 2;
  if (gate) storedControls = gateControlCount;
  if (loudness) storedControls = loudnessControlCount;
  if (tone) storedControls = toneControlCount;
  if (spread) storedControls = spreadControls;
  if (image) storedControls = imageControlCount;
  auto remaining = std::span<const uint8_t>(bytes).subspan(presetTag.size());
  PresetValues values{};
  for (std::size_t i = 0; i < controls.size(); ++i) {
    const float value = i >= storedControls ? controls[i].initial : std::bit_cast<float>(takeU32(remaining));
    if (!std::isfinite(value) || value < 0.0f || value > 1.0f)
      throw std::runtime_error("Invalid control value in rig preset");
    values[i] = value;
  }
  if (!restoreRigState(remaining, RigChange::preset))
    throw std::runtime_error("Could not restore the rig preset");
  flag_state_dirty();
  return values;
}

std::vector<uint8_t> Processor::serialize_plugin_state() const {
  std::lock_guard lock(rigMutex_);
  std::vector<uint8_t> state;
  if (!rig_->legacyCpuState) {
    const auto& preference = rig_->gpuRequested ? gpuStateTag : cpuStateTag;
    state.insert(state.end(), preference.begin(), preference.end());
  }
  const bool hasArtwork = std::any_of(rig_->blocks.begin(), rig_->blocks.end(),
      [](const Block& block) { return !block.names.artwork.empty(); });
  const bool hasCatalog = std::any_of(rig_->blocks.begin(), rig_->blocks.end(),
      [](const Block& block) { return block.names.toneId > 0; });
  const bool hasTally = std::any_of(rig_->blocks.begin(), rig_->blocks.end(),
      [](const Block& block) { return block.names.modelPosition > 0 || block.names.modelCount > 0; });
  const bool hasGear = hasTally || std::any_of(rig_->blocks.begin(), rig_->blocks.end(),
      [](const Block& block) { return !block.names.gear.empty(); });
  if (hasGear || hasCatalog || hasArtwork || std::any_of(rig_->blocks.begin(), rig_->blocks.end(), [](const Block& block) {
        return !block.names.tone.empty() || !block.names.model.empty();
      })) {
    const auto& tag = hasTally ? blockModelTallyTag : hasGear ? blockGearTag : hasCatalog ? blockCatalogTag : hasArtwork ? blockArtworkTag : blockNamesTag;
    state.insert(state.end(), tag.begin(), tag.end());
    appendU32(state, static_cast<uint32_t>(rig_->blocks.size()));
    for (const auto& block : rig_->blocks) {
      appendBlockName(state, block.names.tone);
      appendBlockName(state, block.names.model);
      if (hasArtwork || hasCatalog || hasGear) appendBlockName(state, block.names.artwork);
      if (hasCatalog || hasGear) {
        appendU32(state, static_cast<uint32_t>(block.names.toneId));
        appendU32(state, static_cast<uint32_t>(block.names.modelId));
        appendU32(state, static_cast<uint32_t>(block.names.modelPage));
        appendU32(state, block.names.hasOtherModels);
        if (hasGear) appendBlockName(state, block.names.gear);
        if (hasTally) {
          appendU32(state, static_cast<uint32_t>(block.names.modelPosition));
          appendU32(state, static_cast<uint32_t>(block.names.modelCount));
        }
      }
    }
  }
  if (rig_->simple) {
    state.insert(state.end(), stateTag.begin(), stateTag.end());
    appendAsset(state, bytesOf(rig_->nam));
    appendAsset(state, bytesOf(rig_->cabinet));
    return state;
  }
  const bool monoIr = std::any_of(rig_->blocks.begin(), rig_->blocks.end(), [](const Block& block) {
    return !block.settings.stereoIr;
  });
  const bool bypass = std::any_of(rig_->blocks.begin(), rig_->blocks.end(), [](const Block& block) {
    return !block.settings.enabled;
  });
  const bool hasEq = rig_->route || std::any_of(rig_->blocks.begin(), rig_->blocks.end(), [](const Block& block) {
    return block.settings.eq != BlockEqSettings{};
  });
  const auto& tag = rig_->route ? routedChainTag :
      hasEq ? eqChainTag : monoIr ? irRoutingChainTag : bypass ? bypassChainTag : chainTag;
  state.insert(state.end(), tag.begin(), tag.end());
  appendU32(state, static_cast<uint32_t>(rig_->blocks.size()));
  const bool storePan = rig_->route && rig_->pan != LanePan{};
  if (rig_->route) appendU32(state, rig_->route | (storePan ? storedPanRoute : 0));
  if (rig_->route & mergeRoute) appendU32(state, std::bit_cast<uint32_t>(rig_->mergeOffset));
  if (storePan) {
    for (float position : rig_->pan.position) appendU32(state, std::bit_cast<uint32_t>(position));
    appendU32(state, rig_->pan.linked ? 1u : 0u);
  }
  for (const auto& block : rig_->blocks) {
    state.push_back(static_cast<uint8_t>(block.asset.index()));
    if (rig_->route) state.push_back(static_cast<uint8_t>(block.lane));
    appendU32(state, std::bit_cast<uint32_t>(block.settings.input));
    appendU32(state, std::bit_cast<uint32_t>(block.settings.output));
    appendU32(state, std::bit_cast<uint32_t>(block.settings.mix));
    appendU32(state, std::bit_cast<uint32_t>(block.settings.modelSize));
    appendU32(state, (block.settings.normalizeModel ? normalizeModelFlag : 0u) |
                     (block.settings.enabled ? 0u : bypassBlockFlag) |
                     (block.settings.stereoIr ? 0u : monoIrFlag));
    if (hasEq) {
      const auto& eq = block.settings.eq;
      appendU32(state, (eq.enabled ? 1u : 0u) | (eq.pre ? 2u : 0u));
      for (const auto& band : eq.bands) {
        appendU32(state, static_cast<uint32_t>(band.type));
        appendU32(state, std::bit_cast<uint32_t>(band.frequency));
        appendU32(state, std::bit_cast<uint32_t>(band.gainDb));
        appendU32(state, std::bit_cast<uint32_t>(band.q));
      }
    }
    std::visit([&](const auto& asset) { appendAsset(state, *asset->bytes); }, block.asset);
  }
  return state;
}

bool Processor::deserialize_plugin_state(std::span<const uint8_t> bytes) {
  return restoreRigState(bytes, RigChange::restore);
}

bool Processor::restoreRigState(std::span<const uint8_t> bytes, RigChange change) {
  try {
    auto rig = std::make_unique<Rig>();
    const auto add = [&]<typename Stage>(std::span<const uint8_t> data, BlockSettings settings = {}) {
      if (data.empty()) return;
      auto asset = std::make_shared<Asset<Stage>>();
      asset->bytes = std::make_shared<const std::vector<uint8_t>>(data.begin(), data.end());
      asset->stage.load(*asset->bytes);
      asset->startupFrames = 0;
      rig->blocks.push_back(Block{std::move(asset), settings});
    };
    // Tagless projects always used CPU, including when loaded by a new instance.
    const auto hasTag = [&](const auto& tag) {
      return bytes.size() >= tag.size() && std::equal(tag.begin(), tag.end(), bytes.begin());
    };
    rig->gpuRequested = hasTag(gpuStateTag);
    rig->legacyCpuState = !rig->gpuRequested && !hasTag(cpuStateTag);
    if (!rig->legacyCpuState) {
      bytes = bytes.subspan(gpuStateTag.size());
      if (bytes.empty()) return false;
    }
    std::optional<std::vector<BlockNames>> savedNames;
    const bool hasTally = bytes.size() >= blockModelTallyTag.size() &&
        std::equal(blockModelTallyTag.begin(), blockModelTallyTag.end(), bytes.begin());
    const bool hasGear = hasTally || (bytes.size() >= blockGearTag.size() &&
        std::equal(blockGearTag.begin(), blockGearTag.end(), bytes.begin()));
    const bool hasCatalog = hasGear || (bytes.size() >= blockCatalogTag.size() &&
        std::equal(blockCatalogTag.begin(), blockCatalogTag.end(), bytes.begin()));
    const bool hasArtwork = hasCatalog || (bytes.size() >= blockArtworkTag.size() &&
        std::equal(blockArtworkTag.begin(), blockArtworkTag.end(), bytes.begin()));
    if (hasArtwork || (bytes.size() >= blockNamesTag.size() &&
        std::equal(blockNamesTag.begin(), blockNamesTag.end(), bytes.begin()))) {
      bytes = bytes.subspan(blockNamesTag.size());
      const auto count = takeU32(bytes);
      if (count == 0 || count > maxBlocks || bytes.empty()) return false;
      savedNames.emplace();
      savedNames->reserve(count);
      for (uint32_t i = 0; i < count; ++i) {
        BlockNames names{takeBlockName(bytes), takeBlockName(bytes), {}};
        if (hasArtwork) {
          const auto value = takeAsset(bytes, artworkUrlLimit);
          if (!value.empty()) {
            const std::string_view url(reinterpret_cast<const char*>(value.data()), value.size());
            if (!isArtworkUrl(url)) return false;
            names.artwork = url;
          }
        }
        if (hasCatalog) {
          const auto toneId = takeU32(bytes);
          const auto modelId = takeU32(bytes);
          const auto page = takeU32(bytes);
          const auto hasOthers = takeU32(bytes);
          if (toneId > INT32_MAX || modelId > INT32_MAX || page == 0 || page > 100000 || hasOthers > 1)
            return false;
          names.toneId = static_cast<int>(toneId);
          names.modelId = static_cast<int>(modelId);
          names.modelPage = static_cast<int>(page);
          names.hasOtherModels = hasOthers != 0;
          if (hasGear) names.gear = takeBlockName(bytes);
          if (hasTally) {
            const auto position = takeU32(bytes);
            const auto total = takeU32(bytes);
            if (position > INT32_MAX || total > INT32_MAX) return false;
            names.modelPosition = static_cast<int>(position);
            names.modelCount = static_cast<int>(total);
          }
        }
        savedNames->push_back(std::move(names));
      }
      if (bytes.empty()) return false;
    }
    if (!bytes.empty()) {
      if (bytes.size() < stateTag.size() || bytes.size() > rigLimit + 28 + maxBlocks * (blockOverhead + 1))
        return false;
      const bool simple = std::equal(stateTag.begin(), stateTag.end(), bytes.begin());
      const bool old = std::equal(oldChainTag.begin(), oldChainTag.end(), bytes.begin());
      const bool trim = std::equal(trimChainTag.begin(), trimChainTag.end(), bytes.begin());
      const bool bypass = std::equal(bypassChainTag.begin(), bypassChainTag.end(), bytes.begin());
      const bool routed = std::equal(routedChainTag.begin(), routedChainTag.end(), bytes.begin());
      const bool hasEq = routed || std::equal(eqChainTag.begin(), eqChainTag.end(), bytes.begin());
      const bool irRouting = hasEq || std::equal(irRoutingChainTag.begin(), irRoutingChainTag.end(), bytes.begin());
      if (!simple && !old && !trim && !bypass && !irRouting &&
          !std::equal(chainTag.begin(), chainTag.end(), bytes.begin())) return false;
      bytes = bytes.subspan(stateTag.size());
      if (simple) {
        add.template operator()<NamStage>(takeAsset(bytes, modelLimit));
        add.template operator()<CabinetStage>(takeAsset(bytes, cabinetLimit));
      } else {
        const auto count = takeU32(bytes);
        if (count > maxBlocks) return false;
        if (routed) {
          rig->route = takeU32(bytes);
          constexpr auto allowed = branchRoute | branchFromRightRoute | invertLeftRoute |
              invertRightRoute | alignRoute | mergeRoute | mergeFromRightRoute | storedPanRoute |
              leftInputRoute;
          if (!(rig->route & branchRoute) || (rig->route & ~allowed)) return false;
          if (rig->route & mergeRoute) {
            rig->mergeOffset = std::bit_cast<float>(takeU32(bytes));
            if (!(rig->mergeOffset >= 0 && rig->mergeOffset <= 1)) return false;
          } else if (rig->route & mergeFromRightRoute) {
            return false;
          }
          if (rig->route & storedPanRoute) {
            rig->route &= ~storedPanRoute;
            for (auto& position : rig->pan.position) {
              position = std::bit_cast<float>(takeU32(bytes));
              if (!(position >= 0 && position <= 1)) return false;
            }
            const auto linked = takeU32(bytes);
            if (linked > 1) return false;
            rig->pan.linked = linked != 0;
          }
        }
        for (uint32_t i = 0; i < count; ++i) {
          if (bytes.empty()) return false;
          const auto kind = bytes.front();
          bytes = bytes.subspan(1);
          if (kind > 1) return false;
          auto lane = ChainLane::left;
          if (routed) {
            const auto maxLane = rig->route & mergeRoute ? ChainLane::tail : ChainLane::right;
            if (bytes.empty() || bytes.front() > static_cast<uint8_t>(maxLane)) return false;
            lane = static_cast<ChainLane>(bytes.front());
            bytes = bytes.subspan(1);
          }
          BlockSettings settings;
          if (!old) {
            settings = {std::bit_cast<float>(takeU32(bytes)), std::bit_cast<float>(takeU32(bytes)),
                        std::bit_cast<float>(takeU32(bytes))};
            if (!trim) {
              settings.modelSize = std::bit_cast<float>(takeU32(bytes));
              const auto flags = takeU32(bytes);
              const auto allowed = normalizeModelFlag | ((bypass || irRouting) ? bypassBlockFlag : 0u) |
                  (irRouting ? monoIrFlag : 0u);
              settings.normalizeModel = (flags & normalizeModelFlag) != 0;
              settings.enabled = (flags & bypassBlockFlag) == 0;
              settings.stereoIr = (flags & monoIrFlag) == 0;
              if ((flags & ~allowed) != 0 ||
                  (kind == 1 && (settings.normalizeModel || settings.modelSize != 0.0f)) ||
                  (kind == 0 && !settings.stereoIr))
                return false;
            }
            if (hasEq) {
              const auto flags = takeU32(bytes);
              if (flags > 3) return false;
              settings.eq.enabled = (flags & 1u) != 0;
              settings.eq.pre = (flags & 2u) != 0;
              for (auto& band : settings.eq.bands) {
                const auto type = takeU32(bytes);
                if (type > static_cast<uint32_t>(BlockEqType::highCut)) return false;
                band = {static_cast<BlockEqType>(type),
                        std::bit_cast<float>(takeU32(bytes)),
                        std::bit_cast<float>(takeU32(bytes)),
                        std::bit_cast<float>(takeU32(bytes))};
              }
            }
            if (!validBlockSettings(settings)) return false;
          }
          const auto data = takeAsset(bytes, kind == 0 ? modelLimit : cabinetLimit);
          if (data.empty()) return false;
          if (kind == 0) add.template operator()<NamStage>(data, settings);
          else add.template operator()<CabinetStage>(data, settings);
          rig->blocks.back().lane = lane;
        }
      }
      if (!bytes.empty()) return false;
    }
    if (savedNames) {
      if (savedNames->size() != rig->blocks.size()) return false;
      for (std::size_t i = 0; i < savedNames->size(); ++i)
        rig->blocks[i].names = std::move((*savedNames)[i]);
    }
    std::lock_guard lock(rigMutex_);
    beginA2Edit(*rig);
    if (rigPrepared_) prepareRestoredRig(*rig, change == RigChange::preset);
    publishRig(std::move(rig), change);
    return true;
  } catch (const std::exception& error) {
    pulp::runtime::log_warn("Could not restore TONE3000 rig: {}", error.what());
    return false;
  }
}

}  // namespace t3k

std::unique_ptr<pulp::format::Processor> createTone3000() {
  return std::make_unique<t3k::Processor>();
}

namespace {
std::unique_ptr<pulp::format::Processor> createTone3000Capture(std::string_view format) {
  auto processor = std::make_unique<t3k::Processor>();
  // No directory means no capture thread and no evidence I/O in ordinary sessions.
  if (const char* directory = std::getenv("TONE3000_A2_CAPTURE_DIR"); directory && *directory)
    try {
      if (!processor->enableA2CaptureExport(directory, format))
        pulp::runtime::log_warn("TONE3000 A2 capture directory is unavailable");
    } catch (...) {
      try { pulp::runtime::log_warn("TONE3000 A2 capture directory is unavailable"); } catch (...) {}
    }
  return processor;
}
} // namespace

std::unique_ptr<pulp::format::Processor> createTone3000Vst3() { return createTone3000Capture("vst3"); }
std::unique_ptr<pulp::format::Processor> createTone3000Au() { return createTone3000Capture("au"); }
std::unique_ptr<pulp::format::Processor> createTone3000Clap() { return createTone3000Capture("clap"); }
std::unique_ptr<pulp::format::Processor> createTone3000Aax() { return createTone3000Capture("aax"); }
std::unique_ptr<pulp::format::Processor> createTone3000Standalone() { return createTone3000Capture("standalone"); }
