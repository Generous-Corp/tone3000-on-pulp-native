#pragma once

#include "ChainLane.hpp"

#include "BlockEq.hpp"
#include "BlockSpectrum.hpp"
#include "CabinetStage.hpp"
#include "ChainRate.hpp"
#include "EditorPreferences.hpp"
#include "NoiseGate.hpp"
#include "NamStage.hpp"
#include "MergeStage.hpp"
#include "PitchStage.hpp"
#include "SpreadStage.hpp"
#include "ToneStack.hpp"
#include "Tuner.hpp"

#include <chrono>
#include <pulp/format/processor.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <condition_variable>
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
#include <cstdlib>
#endif
#include <thread>
#include <cmath>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>
#include <variant>

namespace t3k {

inline constexpr pulp::state::ParamID inputLevelId = 1368695258u;
inline constexpr pulp::state::ParamID outputLevelId = 3452570371u;
inline constexpr pulp::state::ParamID gateThresholdId = 3572886496u;
inline constexpr pulp::state::ParamID gateEnabledId = 2784553974u;
inline constexpr pulp::state::ParamID gateReleaseId = 1189775548u;
inline constexpr pulp::state::ParamID gateHoldId = 2725861418u;
inline constexpr pulp::state::ParamID gateRangeId = 2906145586u;
inline constexpr pulp::state::ParamID targetLoudnessId = 826871130u;
inline constexpr pulp::state::ParamID toneBassId = 3875328266u;
inline constexpr pulp::state::ParamID toneMidId = 3501274088u;
inline constexpr pulp::state::ParamID toneTrebleId = 606831207u;
inline constexpr pulp::state::ParamID toneEnabledId = 3963902915u;
inline constexpr pulp::state::ParamID spreadEnabledId = 2093167243u;
inline constexpr pulp::state::ParamID spreadOffsetId = 1808038041u;
inline constexpr pulp::state::ParamID spreadWobbleId = 1919790731u;
inline constexpr pulp::state::ParamID spreadWobbleEnabledId = 2316169968u;
inline constexpr pulp::state::ParamID spreadCrossoverId = 828380740u;
inline constexpr pulp::state::ParamID spreadCrossoverEnabledId = 1765218981u;
inline constexpr pulp::state::ParamID spreadDiffuseEnabledId = 2284269741u;
inline constexpr pulp::state::ParamID outputBalanceId = 2254188278u;
inline constexpr pulp::state::ParamID pitchEnabledId = 1682732260u;
inline constexpr pulp::state::ParamID pitchSemitonesId = 3362729510u;
inline constexpr pulp::state::ParamID pitchStepId = 3727215423u;
inline constexpr pulp::state::ParamID pitchTonalityId = 3851596490u;
inline constexpr pulp::state::ParamID pitchWindowId = 1722843577u;
inline constexpr pulp::state::ParamID pitchMixId = 2054950105u;

struct Control {
  pulp::state::ParamID id;
  const char* name;
  float initial;
  float step = 0.0001f;
};

inline constexpr std::array controls{
    Control{inputLevelId, "inputLevel", 0.5f},
    Control{outputLevelId, "outputLevel", 0.5f},
    Control{gateThresholdId, "gateThreshold", 0.2f},
    Control{gateEnabledId, "gateEnabled", 1.0f, 1.0f},
    Control{gateReleaseId, "gateRelease", 0.5f},
    Control{gateHoldId, "gateHold", 0.1f},
    Control{gateRangeId, "gateRange", 1.0f},
    Control{targetLoudnessId, "targetLoudness", 0.7f},
    Control{toneBassId, "toneBass", 0.5f},
    Control{toneMidId, "toneMid", 0.5f},
    Control{toneTrebleId, "toneTreble", 0.5f},
    Control{toneEnabledId, "toneEqEnabled", 1.0f, 1.0f},
    Control{spreadEnabledId, "spreadEnabled", 0.0f, 1.0f},
    Control{spreadOffsetId, "spreadOffset", .8125f},
    Control{spreadWobbleId, "spreadWobble", .25f},
    Control{spreadWobbleEnabledId, "spreadWobbleEnabled", 1.0f, 1.0f},
    Control{spreadCrossoverId, "spreadCrossover", .5f},
    Control{spreadCrossoverEnabledId, "spreadCrossoverEnabled", 1.0f, 1.0f},
    Control{spreadDiffuseEnabledId, "spreadDiffuseEnabled", 1.0f, 1.0f},
    Control{outputBalanceId, "outputBalance", .5f},
    Control{pitchEnabledId, "pitchEnabled", 0.f, 1.f},
    Control{pitchSemitonesId, "pitchSemitones", .5f, 0.f},
    Control{pitchStepId, "pitchStep", 1.f, 1.f},
    Control{pitchTonalityId, "pitchTonality", 1.f, 0.f},
    Control{pitchWindowId, "pitchWindow", 1.f / 3.f, 1.f / 3.f},
    Control{pitchMixId, "pitchMix", 1.f, 0.f},
};
inline constexpr std::size_t toneControlCount = 12;
inline constexpr std::size_t spreadControlCount = 7;
inline constexpr std::size_t imageControlCount = toneControlCount + spreadControlCount + 1;

using PresetValues = std::array<float, controls.size()>;

struct BlockSettings {
  float input = 0.5f;
  float output = 0.5f;
  float mix = -1.0f;  // Use the model or IR's default mix.
  float modelSize = 0.0f;
  bool normalizeModel = false;
  bool enabled = true;
  bool stereoIr = true;
  BlockEqSettings eq;
  bool operator==(const BlockSettings&) const = default;
};

inline float levelDb(float value) { return (value - 0.5f) * 48.0f; }
inline float gateThresholdDb(float value) { return -100.0f + 100.0f * value; }
inline float gateReleaseMs(float value) { return 5.0f * std::pow(100.0f, value); }
inline float gateHoldMs(float value) { return 200.0f * value; }
inline float gateRangeDb(float value) { return 20.0f + 60.0f * value; }
inline float targetLoudnessDb(float value) { return -60.0f + 60.0f * value; }
inline float toneControlOffset(float value) {
  // Round the stored normalized value to the knob scale before centering it.
  const float knob = static_cast<float>(static_cast<double>(value) * 10.0);
  return knob - 5.0f;
}
inline float toneBassDb(float value) { return toneControlOffset(value) * 4.0f; }
inline float toneMidDb(float value) { return toneControlOffset(value) * 3.0f; }
inline float toneTrebleDb(float value) { return toneControlOffset(value) * 2.0f; }

struct BlockNames {
  std::string tone;
  std::string model;
  std::string artwork;
  int toneId = 0;
  int modelId = 0;
  int modelPage = 1;
  bool hasOtherModels = false;
  std::string gear;
  int modelPosition = 0;
  int modelCount = 0;
};

class Processor final : public pulp::format::Processor {
public:
  explicit Processor(std::string preferencesPath = editorPreferencesPath())
      : preferencesPath_(std::move(preferencesPath)) {}

  ~Processor() override;
  void release() override;

  // Headless parity reference. Delay the CPU stream before the return converter.
  static std::unique_ptr<Processor> makeDelayReference(std::size_t chainFrames) {
    auto processor = std::make_unique<Processor>();
    // This controlled renderer supplies a fixed block and its own pacing.
    processor->observeHost_ = false;
    processor->referenceDelay_.resize(chainFrames);
    return processor;
  }

  static constexpr std::size_t maxBlocks = 16;
  pulp::format::PluginDescriptor descriptor() const override {
    return {
        .name = PULP_PLUGIN_NAME,
        .manufacturer = PULP_PLUGIN_VENDOR,
        .bundle_id = PULP_BUNDLE_ID,
        .version = PULP_PLUGIN_VERSION,
        .category = pulp::format::PluginCategory::Effect,
        .input_buses = {{"Input", 2, false}},
        .output_buses = {{"Output", 2, false}},
        .tail_samples = tailSamples_.load(std::memory_order_relaxed),
        .supported_bus_layouts = {{{2}, {2}, "Stereo"}, {{1}, {1}, "Mono"}},
    };
  }

  void define_parameters(pulp::state::StateStore& store) override {
    for (const auto& control : controls) {
      store.add_parameter({.id = control.id, .name = control.name,
                           .range = {0.0f, 1.0f, control.initial, control.step},
                           .automatable = control.id != pitchWindowId});
    }
  }

  int latency_samples() const override {
    return latency_.load(std::memory_order_relaxed) + pitchLatency_.load(std::memory_order_relaxed);
  }

  bool wants_sample_accurate_parameters() const override { return false; }

  void loadModel(const std::filesystem::path& file, bool append = false);
  void loadCabinet(const std::filesystem::path& file, bool append = false);
  using BlockNames = t3k::BlockNames;
  BlockNames blockNames(std::size_t index) const;
  ChainLane blockLane(std::size_t index) const;
  ChainRouting chainRouting() const;
  struct CatalogReplaceTarget {
    std::size_t index;
    std::weak_ptr<const void> identity;
  };
  std::optional<CatalogReplaceTarget> catalogReplaceTarget(std::size_t index) const;
  void loadCatalogAsset(std::vector<uint8_t> bytes, bool isModel, bool append,
                        std::optional<CatalogReplaceTarget> replace = {}, BlockNames names = {});
  void clearBlocks();
  bool removeLastBlock();
  bool removeBlock(std::size_t index);
  bool moveBlock(std::size_t from, std::size_t to);
  bool createMerge(std::size_t after);
  bool removeMerge();
  struct MergeAlignment { bool enabled; float offset; };
  std::optional<MergeAlignment> mergeAlignment() const;
  bool setMergeAlignment(MergeAlignment alignment);
  std::array<bool, 2> lanePolarity() const;
  bool setLanePolarity(std::size_t channel, bool inverted);
  LanePan lanePan() const;
  bool setLanePan(LanePan pan);
  bool lanePanAvailable() const;
  bool swapStereoLanes();
  void setLaneSolo(std::size_t channel, bool solo) noexcept {
    if (channel < laneSolo_.size() && hasBranchedRouting()) laneSolo_[channel].store(solo);
  }
  std::array<bool, 2> laneSolo() const noexcept {
    return {laneSolo_[0].load(), laneSolo_[1].load()};
  }
  std::pair<bool, bool> historyAvailability() const;
  bool undoChain();
  bool redoChain();
  std::size_t blockCount() const;
  uint64_t restoreGeneration() const;
  std::optional<BlockSettings> blockSettings(std::size_t index) const;
  bool blockIsModel(std::size_t index) const;
  std::optional<NamTierOptions> blockTierOptions(
      std::size_t index, std::weak_ptr<const void>* displayedModel = nullptr) const;
  bool setBlockTier(const CatalogReplaceTarget& target, uint64_t expectedRestoreGeneration, bool high);
  bool blockHasTiers(std::size_t index) const { return blockTierOptions(index).has_value(); }
  bool blockHasStereoIr(std::size_t index) const;
  struct GpuStatus {
    bool requested = false;
    bool available = false;
    int latencySamples = 0;
    std::size_t cpuStages = 0, gpuStages = 0, gpuEligibleStages = 0;
    std::size_t activeGpuStages = 0, primingStages = 0, fallbackStages = 0;
    std::size_t a2LiteStages = 0, a2FullStages = 0, activeA2GpuStages = 0;
    // Prepared A2 stages by the thread that hands their blocks to the GPU.
    std::size_t a2RealtimeWorkers = 0, a2FallbackWorkers = 0;
    std::string_view a2Refusal;
    std::string_view a2Summary;
    // Indexed by rig block, like the renderer's per-stage shadow report.
    std::array<a2::EarlyCallback, maxBlocks> a2EarlyCallbacks{};
    bool mixedDeliveryHistory = false;
    std::size_t workerShadowStages = 0;
    uint64_t gpuBlocks = 0, fallbackBlocks = 0, completedBlocks = 0;
    uint64_t dropoutBlocks = 0, protectedCpuBlocks = 0;
    pulp::gpu_audio::GpuAudioRecoveryReason recovery{};
    std::string_view problem;
    GpuEligibility problemModel = GpuEligibility::Empty;

    // Counters alone cannot tell us which engine delivered the last block.
    // Require both GPU selection and a GPU delivery on the same stage.
    bool gpuActive() const noexcept { return activeGpuStages != 0; }
    bool hasEarlyCallback() const noexcept { return a2Refusal == "early_callback"; }

    // Each stage supplies a static-lifetime refusal. A failed preparation
    // explains more than a CPU-only sibling, regardless of model order.
    void noteModel(GpuEligibility model, std::string_view failure) noexcept {
      if (model == GpuEligibility::Eligible) {
        ++gpuEligibleStages;
        available |= failure.empty();
      }
      const bool failed = model == GpuEligibility::Eligible && !failure.empty();
      if (hasEarlyCallback() || (!problem.empty() && (!failed || problemModel == GpuEligibility::Eligible)))
        return;
      problem = failure.empty() ? gpuEligibilityText(model) : failure;
      if (!problem.empty()) problemModel = model;
    }

    void noteA2(const a2::StageStatus& stage, std::size_t index) noexcept {
      if (stage.tier) {
        if (stage.tier->kind == A2Model::Kind::Lite) ++a2LiteStages;
        else ++a2FullStages;
      }
      a2RealtimeWorkers += stage.worker == A2WorkerMode::realtime;
      a2FallbackWorkers += stage.worker == A2WorkerMode::sdk_fallback;
      if (stage.eligible) {
        ++gpuEligibleStages;
        available = true;
      }
      if (stage.reason.empty()) return;
      // A runtime stop takes precedence over a sibling's preparation
      // refusal. Keep every stopped stage's own pair in the same snapshot.
      const bool early = stage.earlyCallback.required_ns != 0;
      if (early) a2EarlyCallbacks[index] = stage.earlyCallback;
      if (a2Refusal.empty() || early) {
        a2Refusal = stage.reason;
        a2Summary = stage.explanation.summary;
      }
      if (early || problem.empty() ||
          (problemModel != GpuEligibility::Eligible && problemModel != GpuEligibility::A2)) {
        problem = stage.explanation.detail;
        problemModel = GpuEligibility::A2;
      }
    }

    void addGpuStage(const pulp::gpu_audio::GpuAudioStatus& transport,
                     const GpuNam::Delivery& delivery, const a2::StageStatus* a2Stage = nullptr) noexcept {
      using namespace pulp::gpu_audio;
      ++gpuStages;
      workerShadowStages += transport.shadow_mode == GpuAudioShadowMode::Worker;
      const auto engine = a2Stage && !a2Stage->providerActive ? GpuAudioEngine::Cpu : transport.selected_engine;
      if (engine == GpuAudioEngine::Gpu) {
        if (delivery.gpu_blocks) {
          ++activeGpuStages;
          if (a2Stage) ++activeA2GpuStages;
          mixedDeliveryHistory |= delivery.cpu_fallback_blocks != 0;
        } else if (delivery.cpu_fallback_blocks) ++fallbackStages;
        else ++primingStages;
      } else if (engine == GpuAudioEngine::Cpu) {
        ++fallbackStages;
      }
      gpuBlocks += delivery.gpu_blocks;
      fallbackBlocks += delivery.cpu_fallback_blocks;
      completedBlocks += transport.produced_blocks;
      if (transport.recovery_reason != GpuAudioRecoveryReason::None)
        recovery = transport.recovery_reason;
    }
  };
  GpuStatus gpuStatus() const;

  // Control thread. A capture can describe a failure. The operator supplies
  // the host schedule and audio evidence independently after playback.
  struct A2Capture {
    std::uint64_t rigGeneration = 0;
    std::size_t child = 0;
    std::string modelId, modelSha256, calibration;
    A2WorkerMode worker = A2WorkerMode::none;
    int addedLatency = 0, reportedLatency = 0;
    // A failed capture is still useful for diagnosis. Its counters cannot be
    // attributed to the armed model if the rig changed during the window.
    bool singleRig = false;
    bool exportWindowFailed = false; // Frozen window verdict; not a raw schema field.
    bool automaticExport = false;
    bool lifecycleDetached = false; // Frozen at take, independent of worker scheduling.
    bool deadlineDetached = false; // Frozen at take; window failure remains separate.
    std::uint64_t ticket = 0; // Internal ownership identity; not a raw schema field.
    std::unique_ptr<a2::CallbackWindow::Window> timing;
  };
  bool armA2Capture(std::uint64_t earliestNs);
  // Audio-thread safe. A host driving several processors from one callback
  // stores that callback's entry time here before it calls process(), and 0 when
  // no shared capture is running. It only decides where a capture window starts.
  void setCaptureEntryStamp(std::uint64_t ns) noexcept { captureEntryNs_.store(ns, std::memory_order_relaxed); }
  std::uint64_t captureEntryStamp() const noexcept { return captureEntryNs_.load(std::memory_order_relaxed); }
  std::unique_ptr<A2Capture> takeA2Capture(bool includePartial = false);
  // Opt-in diagnostic export. The worker owns serialization and disk I/O.
  bool enableA2CaptureExport(std::filesystem::path directory, std::string_view format);

  void setGpuRequested(bool requested);
  // Control/UI idle service for a retry deferred by retired-reader quiescence.
  bool serviceA2Control();
  bool setBlockSettings(std::size_t index, BlockSettings settings,
                        std::optional<uint64_t> expectedRestoreGeneration = {});
  void savePreset(const std::filesystem::path& file) const;
  PresetValues loadPreset(const std::filesystem::path& file);
  std::vector<uint8_t> serialize_plugin_state() const override;
  bool deserialize_plugin_state(std::span<const uint8_t> bytes) override;

  void prepare(const pulp::format::PrepareContext& context) override {
    std::fill(referenceDelay_.begin(), referenceDelay_.end(), std::array<float, 2>{});
    referenceDelayPosition_ = 0;
    inputLevel_ = state().param_reader(inputLevelId);
    outputLevel_ = state().param_reader(outputLevelId);
    gateThreshold_ = state().param_reader(gateThresholdId);
    gateEnabled_ = state().param_reader(gateEnabledId);
    gateRelease_ = state().param_reader(gateReleaseId);
    gateHold_ = state().param_reader(gateHoldId);
    gateRange_ = state().param_reader(gateRangeId);
    targetLoudness_ = state().param_reader(targetLoudnessId);
    toneBass_ = state().param_reader(toneBassId);
    toneMid_ = state().param_reader(toneMidId);
    toneTreble_ = state().param_reader(toneTrebleId);
    toneEnabled_ = state().param_reader(toneEnabledId);
    for (std::size_t i = 0; i < spreadControls_.size(); ++i)
      spreadControls_[i] = state().param_reader(controls[toneControlCount + i].id);
    outputBalance_ = state().param_reader(outputBalanceId);
    for (std::size_t i = 0; i < pitchControls_.size(); ++i)
      pitchControls_[i] = state().param_reader(controls[imageControlCount + i].id);
    pitchRate_ = context.sample_rate;
    pitchScratch_.resize(std::max(1, context.max_buffer_size));
    pitch_.prepare(pitchRate_);
    updatePitch();
    stereoOutput_.store(context.output_channels > 1, std::memory_order_relaxed);
    appliedBalance_ = context.output_channels > 1 && spreadControls_[0].get() >= .5f
        ? outputBalance_.get() : .5f;
    for (std::size_t channel = 0; channel < imageBalance_.size(); ++channel) {
      imageBalance_[channel].set_ramp_time(.02f, static_cast<float>(context.sample_rate));
      imageBalance_[channel].set_immediate(balanceGain(appliedBalance_, channel));
    }
    spread_.prepare(context.sample_rate);
    toneStack_.prepare(context.sample_rate);
    tuner_.prepare(context.sample_rate);
    lastGateRelease_ = -1.0f;
    rampSamples_ = std::max(1, static_cast<int>(context.sample_rate * 0.02));
    remaining_ = 0;
    // A host can change rate partway through a restore. Keep the same fade
    // progress so the old frame count cannot produce a negative gain.
    const int fadeSamples = std::max(1, static_cast<int>(context.sample_rate * 0.025));
    if (restoreFadeRemaining_ > 0 && fadeSamples != restoreFadeSamples_)
      restoreFadeRemaining_ = static_cast<int>(std::lround(
          static_cast<double>(restoreFadeRemaining_) * fadeSamples / restoreFadeSamples_));
    restoreFadeSamples_ = fadeSamples;
    outputGain_ = outputTarget_ = gain(outputLevel_.get());
    gate_.prepare(context.sample_rate);
    convertRate_ = ChainRate::needsConversion(context.sample_rate);
    for (auto& gain : laneAudibility_) {
      gain.set_ramp_time(.02f, context.sample_rate);
      gain.set_immediate(1.0f);
    }
    lanePan_.prepare(context.sample_rate);
    merge_.prepare(ChainRate::processingRate(context.sample_rate));
    mergePrepared_ = false;
    prepareRig(context.sample_rate, context.max_buffer_size,
               chainRate_.prepare(context.sample_rate, context.max_buffer_size));
    const float k = std::tan(std::numbers::pi_v<float> * (5.0f / static_cast<float>(context.sample_rate)));
    dcB0_ = 1.0f / (1.0f + k);
    dcA1_ = (k - 1.0f) * dcB0_;
    dcDelay_.fill(0.0f);
  }

  struct MeterPeaks {
    float input;
    float output;
  };

  void setMetering(bool enabled) noexcept {
    if (enabled) {
      meterReaders_.fetch_add(1, std::memory_order_relaxed);
    } else {
      meterReaders_.fetch_sub(1, std::memory_order_relaxed);
    }
  }

  struct MainMeterPeaks {
    float input;
    float left;
    float right;
    bool stereo;
  };

  bool supportsStereoOutput() const noexcept {
    return stereoOutput_.load(std::memory_order_relaxed);
  }
  bool hasBranchedRouting() const noexcept {
    return branchedRouting_.load(std::memory_order_relaxed);
  }

  float takeCallbackLoadPercent() noexcept {
    return callbackLoadPercent_.exchange(0, std::memory_order_relaxed);
  }

  MainMeterPeaks takeMeterPeaks() noexcept {
    return {inputMeterPeak_.exchange(0.0f, std::memory_order_relaxed),
            outputMeterPeaks_[0].exchange(0.0f, std::memory_order_relaxed),
            outputMeterPeaks_[1].exchange(0.0f, std::memory_order_relaxed),
            outputMetersStereo_.load(std::memory_order_relaxed)};
  }

  TunerInput& tuner() noexcept { return tuner_; }
  BlockSpectrum& blockSpectrum() noexcept { return blockSpectrum_; }

  void setBlockMetering(std::size_t index, bool enabled) noexcept {
    if (index >= blockMeters_.size()) return;
    auto& readers = blockMeters_[index].readers;
    if (enabled) readers.fetch_add(1, std::memory_order_relaxed);
    else readers.fetch_sub(1, std::memory_order_relaxed);
  }

  MeterPeaks takeBlockMeterPeaks(std::size_t index) noexcept {
    if (index >= blockMeters_.size()) return {};
    auto& meter = blockMeters_[index];
    return {meter.input.exchange(0, std::memory_order_relaxed),
            meter.output.exchange(0, std::memory_order_relaxed)};
  }

  void process(pulp::audio::BufferView<float>& output,
               const pulp::audio::BufferView<const float>& input,
               pulp::midi::MidiBuffer&, pulp::midi::MidiBuffer&,
               const pulp::format::ProcessContext& context) override {
    // The capture clock is independent of the admission clock and the
    // editor meter. The inactive path only checks the request flag.
    const auto captureNow = []() noexcept {
      return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now().time_since_epoch()).count());
    };
    // A host that drives several processors from one callback (the four-lane
    // Standalone) gives them one shared entry stamp, so every window starts at
    // the same callback. Zero, the default, reads this processor's own clock.
    const auto beginNow = [this, &captureNow]() noexcept {
      const auto shared = captureEntryNs_.load(std::memory_order_relaxed);
      return shared == a2::stopEntryStamp ? 0 : shared ? shared : captureNow();
    };
    const auto armedAtEntry = captureExportArmedGeneration_.load(std::memory_order_acquire);
    if (armedAtEntry != 0 &&
        (!context.is_realtime() || context.reset_requested || context.transport_jump ||
         context.timing.discontinuity))
      callbackWindow_.markFailed();
    auto capture = callbackWindow_.begin(beginNow);
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
    if (capture && testCaptureWriterPause_.load(std::memory_order_acquire) &&
        !testA2CapturePause([this] {
              return testCaptureWriterPause_.load(std::memory_order_acquire) &&
                  !captureExportStop_.load(std::memory_order_acquire);
            },
                            testCaptureWriterReached_, 7)) return;
#endif
    if (capture) {
      // The shared stamp only gated the window and names the cycle. This lane's start is its own reading.
      auto& row = capture.block();
      if (const auto shared = captureEntryNs_.load(std::memory_order_relaxed)) {
        row.cycleNs = shared;
        row.startNs = captureNow();
      }
      row.startTicks = a2::machTicks();
    }
    // Require four stable callbacks before admission. Once confirmed, keep
    // processing the incoming samples across seeks and resets just as the CPU
    // does. A changed size, invalid frame report or offline mode still stops it.
    const bool realtimeBlock = context.is_realtime() && context.num_samples > 0 &&
        context.num_samples <= rigFrames_ && static_cast<std::size_t>(context.num_samples) == output.num_samples();
    const auto observed = observeHost_ ? published_.observe(observedBlock_,
        output.num_samples(), realtimeBlock,
        context.reset_requested || context.transport_jump) : 0;
    const bool meterAudio = meterReaders_.load(std::memory_order_relaxed) != 0;
    RigRead read(*this);
    if (capture) {
      auto& row = capture.block();
      row.hostTimeNs = context.host_time_ns;
      row.hostTimeValid = context.has_transport(pulp::format::TransportField::HostTime);
      row.position = context.position_samples;
      row.positionValid = context.has_transport(pulp::format::TransportField::SamplePosition);
      row.steadySample = context.timing.steady_sample;
      row.steadySampleValid = context.timing.has_steady_sample;
      row.timingDiscontinuity = context.timing.discontinuity;
      row.rigGeneration = read.rig->captureGeneration;
      row.sampleRate = context.sample_rate;
      row.frames = output.num_samples();
      row.realtime = realtimeBlock;
      row.discontinuity = context.timing.discontinuity || context.reset_requested ||
                          context.transport_jump || context.is_bypassed ||
                          context.is_tail_drain;
      row.before = captureDelivery(*read.rig);
    }
    // Take the ticket inside the reader lifetime. A control thread that
    // observes this ticket must see either our reader or our finished audio.
    if (observeHost_) a2Callbacks_.fetch_add(1);
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
    const auto injectedStamp = testA2CallbackClock_.load(std::memory_order_relaxed);
#endif
    const auto start = meterAudio || read.rig->hasA2Gpu
        ? ([&] {
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
            if (injectedStamp) {
              const auto nanoseconds = testA2CallbackClock_.fetch_add(
                  testA2CallbackStep_.load(std::memory_order_relaxed), std::memory_order_relaxed);
              return std::chrono::steady_clock::time_point(
                  std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                      std::chrono::nanoseconds(nanoseconds)));
            }
#endif
            return std::chrono::steady_clock::now();
          }())
        : std::chrono::steady_clock::time_point{};
    if (!read.rig->hasA2Gpu) lastA2Callback_ = {};
    if (read.rig->hasA2Gpu) {
      // The host can resume before the control worker has finished (or
      // even noticed) a long stop. Never submit a cold GPU block then.
      const auto previous = std::exchange(lastA2Callback_, start);
      const bool paused = previous.time_since_epoch().count() && start - previous >= a2IdleLimit;
      const auto stamp = std::chrono::duration_cast<std::chrono::nanoseconds>(start.time_since_epoch()).count();
      for (const auto& block : read.rig->blocks) {
        if (!block.settings.enabled) continue;
        if (const auto model = std::get_if<ModelAsset>(&block.asset)) {
          const bool current = !observeHost_ || (observed && observed == block.a2Observation);
          (*model)->stage.beginA2Callback(stamp > 0 ? static_cast<uint64_t>(stamp) : 0,
                                         output.num_samples(), context.is_realtime(), current,
                                         observeHost_ && paused);
        }
      }
    }
    if (read.rig->restoreGeneration != lastRestoreGeneration_) {
      lastRestoreGeneration_ = read.rig->restoreGeneration;
      restoreFadeRemaining_ = useSerialGpuStartup(*read.rig) ? 0 : restoreFadeSamples_;
      mergePrepared_ = false;
    }
    auto* nam = read.rig->nam ? &read.rig->nam->stage : nullptr;
    auto* cabinet = read.rig->cabinet ? &read.rig->cabinet->stage : nullptr;
    const bool branched = read.rig->route != 0;
    const bool merged = (read.rig->route & mergeRoute) != 0;
    const bool stereoIr = read.rig->stereoStartIr && read.rig->stereoStartIr->stage.stereo() &&
                          output.num_channels() > 1;
    const auto& [spreadEnabled, spreadOffset, wobbleDepth, wobbleEnabled,
                 crossover, crossoverEnabled, diffuseEnabled] = spreadControls_;
    const bool stereoOutput = output.num_channels() > 1;
    const bool spreadEnabledNow = !branched && stereoOutput && spreadEnabled.get() >= .5f;
    if (stereoOutput && !branched)
      spread_.setTarget(spreadEnabledNow, spreadOffset.get(),
                        wobbleEnabled.get() >= .5f ? wobbleDepth.get() : 0.f, crossover.get(),
                        crossoverEnabled.get() >= .5f, diffuseEnabled.get() >= .5f);
    else
      spread_.stop();
    const float balance = spreadEnabledNow || (branched && !merged) ? outputBalance_.get() : .5f;
    if (balance != appliedBalance_) {
      appliedBalance_ = balance;
      for (std::size_t channel = 0; channel < imageBalance_.size(); ++channel)
        imageBalance_[channel].set_target(balanceGain(balance, channel));
    }
    const bool balanceActive = balance != .5f || imageBalance_[0].is_smoothing();
    const bool mergeStereo = merged && stereoOutput && !read.rig->tailHasNam;
    const bool stereoImage = stereoOutput && ((branched && !merged) || mergeStereo || stereoIr ||
                                               spread_.running() || (!merged && balanceActive));
    const auto solo = laneSolo();
    const float hearLeft = solo[1] && !solo[0] ? 0.f : 1.f;
    const float hearRight = solo[0] && !solo[1] ? 0.f : 1.f;
    if (branched && !merged) {
      lanePan_.setTarget(read.rig->pan.position);
      if (laneAudibility_[0].target() != hearLeft) laneAudibility_[0].set_target(hearLeft);
      if (laneAudibility_[1].target() != hearRight) laneAudibility_[1].set_target(hearRight);
    }
    float mergeLeft = 1, mergeRight = 1;
    if (merged) {
      merge_.setPan(read.rig->pan.position);
      const auto mergeBalance = outputBalance_.get();
      mergeLeft = balanceGain(mergeBalance, 0) * ((read.rig->route & invertLeftRoute) ? -1.f : 1.f);
      mergeRight = balanceGain(mergeBalance, 1) * ((read.rig->route & invertRightRoute) ? -1.f : 1.f);
      mergeLeft *= hearLeft;
      mergeRight *= hearRight;
      if (!mergePrepared_) {
        merge_.reset(read.rig->mergeOffset, (read.rig->route & alignRoute) != 0, mergeLeft, mergeRight);
        mergePrepared_ = true;
      } else {
        merge_.setAlignment(read.rig->mergeOffset, (read.rig->route & alignRoute) != 0);
      }
    } else {
      mergePrepared_ = false;
    }
    const float inputGain = gain(inputLevel_.get());
    const bool gateEnabled = gateEnabled_.get() >= 0.5f;
    if (gateEnabled) {
      if (!gateWasEnabled_) gate_.reset();
      const float normalizedRelease = gateRelease_.get();
      if (normalizedRelease != lastGateRelease_) {
        lastGateRelease_ = normalizedRelease;
        gateReleaseMs_ = gateReleaseMs(normalizedRelease);
      }
      gate_.setParams({gateThresholdDb(gateThreshold_.get()), gateReleaseMs_,
                      gateHoldMs(gateHold_.get()), gateRangeDb(gateRange_.get())});
    }
    gateWasEnabled_ = gateEnabled;
    const bool toneActive = toneStack_.configure(toneEnabled_.get() >= 0.5f,
        {toneBassDb(toneBass_.get()), toneMidDb(toneMid_.get()), toneTrebleDb(toneTreble_.get())});
    const float nextTarget = tuner_.muted() ? 0.0f : gain(outputLevel_.get());
    if (nextTarget != outputTarget_) {
      outputTarget_ = nextTarget;
      remaining_ = rampSamples_;
      outputStep_ = (outputTarget_ - outputGain_) / static_cast<float>(remaining_);
    }

    const auto* left = input.num_channels() > 0 ? input.channel_ptr(0) : nullptr;
    const auto* right = input.num_channels() > 1 ? input.channel_ptr(1) : nullptr;
    // Upstream branches select Left before the head. Older rigs keep the stereo average.
    const bool foldDown = right && !(read.rig->route & leftInputRoute);
    tuner_.capture(left, foldDown ? right : nullptr, input.num_samples());
    if (meterAudio && left) {
      float peak = 0;
      if (foldDown) {
        for (std::size_t i = 0; i < input.num_samples(); ++i)
          peak = std::max(peak, std::abs(left[i] * 0.5f + right[i] * 0.5f));
      } else {
        for (std::size_t i = 0; i < input.num_samples(); ++i)
          peak = std::max(peak, std::abs(left[i]));
      }
      accumulatePeak(inputMeterPeak_, peak * inputGain);
    }
    auto gateInput = [&](std::size_t sample) {
      float mono = left ? left[sample] : 0.0f;
      if (foldDown) mono = mono * 0.5f + right[sample] * 0.5f;
      const float driven = mono * inputGain;
      return gateEnabled ? gate_.processMono(driven) : driven;
    };
    auto writeOutput = [&](std::size_t sample, float wet, float wetRight) {
      if (branched && !merged) {
        if (read.rig->route & invertLeftRoute) wet = -wet;
        if (read.rig->route & invertRightRoute) wetRight = -wetRight;
        if (hearLeft != 1 || hearRight != 1 || laneAudibility_[0].is_smoothing() ||
            laneAudibility_[1].is_smoothing()) {
          wet *= laneAudibility_[0].next();
          wetRight *= laneAudibility_[1].next();
        }
        if (balanceActive) {
          wet *= imageBalance_[0].next();
          wetRight *= imageBalance_[1].next();
        }
        if (stereoOutput) lanePan_.process(wet, wetRight);
        else wet = (wet + wetRight) * .5f;
      } else if (stereoImage && spread_.running()) {
        const auto image = spread_.process(wet, stereoIr ? wetRight : wet);
        wet = image.first;
        wetRight = image.second;
      } else if (!stereoIr && !mergeStereo) {
        wetRight = wet;
      }
      if (!branched && stereoOutput && balanceActive) {
        wet *= imageBalance_[0].next();
        wetRight *= imageBalance_[1].next();
      }
      if (remaining_ > 0)
        outputGain_ = --remaining_ == 0 ? outputTarget_ : outputGain_ + outputStep_;
      auto highpass = [&](float sampleValue, std::size_t channel) {
        const float filtered = dcB0_ * sampleValue + dcDelay_[channel];
        dcDelay_[channel] = -dcB0_ * sampleValue - dcA1_ * filtered;
        return filtered;
      };
      float restoreGain = 1.0f;
      if (restoreFadeRemaining_ > 0)
        restoreGain -= static_cast<float>(--restoreFadeRemaining_) / restoreFadeSamples_;
      auto postChain = [&](float value, std::size_t channel) {
        const float filtered = highpass(value, channel) * restoreGain;
        return (toneActive ? toneStack_.process(filtered, channel) : filtered) * outputGain_;
      };
      const float leftOutput = postChain(wet, 0);
      if (stereoImage) {
        output.channel_ptr(0)[sample] = leftOutput;
        output.channel_ptr(1)[sample] = postChain(wetRight, 1);
        return;
      }
      dcDelay_[1] = dcDelay_[0];
      for (std::size_t channel = 0; channel < output.num_channels(); ++channel)
        output.channel_ptr(channel)[sample] = leftOutput;
    };

    auto renderChain = [&](std::size_t frames, auto source, auto sink) {
      if (!read.rig->compact) {
        for (std::size_t offset = 0; offset < frames; offset += chainScratch_.size()) {
          const auto count = std::min(chainScratch_.size(), frames - offset);
          for (std::size_t i = 0; i < count; ++i) chainScratch_[i] = source(offset + i);
          auto leftLane = std::span<float>(chainScratch_).first(count);
          auto rightLane = std::span<float>(rightScratch_).first(count);
          const auto target = targetLoudnessDb(targetLoudness_.get());
          if (branched) {
            renderSerial(*read.rig, leftLane, {}, target, meterAudio, ChainLane::head);
            std::copy(leftLane.begin(), leftLane.end(), rightLane.begin());
            renderSerial(*read.rig, leftLane, {}, target, meterAudio, ChainLane::left);
            renderSerial(*read.rig, rightLane, {}, target, meterAudio, ChainLane::right);
            if (merged) {
              merge_.process(leftLane, rightLane, mergeLeft, mergeRight, mergeStereo);
              renderSerial(*read.rig, leftLane,
                           mergeStereo || stereoIr ? rightLane : std::span<float>{},
                           target, meterAudio, ChainLane::tail, mergeStereo);
            }
          } else {
            renderSerial(*read.rig, leftLane, stereoIr ? rightLane : std::span<float>{}, target, meterAudio);
          }
          for (std::size_t i = 0; i < count; ++i)
            sink(offset + i, leftLane[i], branched || stereoIr ? rightLane[i] : leftLane[i]);
        }
        return;
      }
      const std::size_t cabinetIndex = nam ? 1 : 0;
      const bool meterNam = meterAudio && nam && blockMeterRequested(0);
      const bool meterCabinet = meterAudio && cabinet && blockMeterRequested(cabinetIndex);
      MeterPeaks namPeaks{}, cabinetPeaks{};
      const auto spectrumSelection = blockSpectrum_.selection();
      const bool spectrumNam = nam && BlockSpectrum::selected(spectrumSelection, 0);
      const bool spectrumCabinet = cabinet && BlockSpectrum::selected(spectrumSelection, cabinetIndex);
      const auto applyIr = [&](std::size_t frame, float value) {
        const float wet = cabinet ? cabinet->process(value) : value;
        const float wetRight = stereoIr ? cabinet->process(value, 1) : wet;
        if (meterCabinet) {
          cabinetPeaks.input = std::max(cabinetPeaks.input, std::abs(value));
          cabinetPeaks.output = std::max({cabinetPeaks.output, std::abs(wet), std::abs(wetRight)});
        }
        if (spectrumCabinet) blockSpectrum_.capture(spectrumSelection, wet, wetRight);
        sink(frame, wet, wetRight);
      };
      if (!nam || !nam->active()) {
        for (std::size_t i = 0; i < frames; ++i) applyIr(i, source(i));
      } else {
        const float normalization = read.rig->normalizeNam
            ? nam->normalizationGain(targetLoudnessDb(targetLoudness_.get())) : 1.0f;
        for (std::size_t offset = 0; offset < frames; offset += nam->chunkSize()) {
          const auto count = std::min(nam->chunkSize(), frames - offset);
          auto* modelInput = nam->input();
          for (std::size_t i = 0; i < count; ++i) modelInput[i] = source(offset + i);
          // A mix edit can expose the dry tap on the same delayed stage
          // when leaving compact playback, including a deferred promotion.
          if (nam->latencySamples())
            for (std::size_t i = 0; i < count; ++i) nam->delayDry(static_cast<float>(modelInput[i]));
          if (meterNam) namPeaks.input = std::max(namPeaks.input, peakOf(modelInput, count));
          const auto* modelOutput = nam->process(count, gpuProtection_, frames - offset);
          if (meterNam) namPeaks.output = std::max(namPeaks.output, peakOf(modelOutput, count));
          for (std::size_t i = 0; i < count; ++i) {
            const auto wet = static_cast<float>(modelOutput[i]) * normalization;
            if (spectrumNam) blockSpectrum_.capture(spectrumSelection, wet, wet);
            applyIr(offset + i, wet);
          }
        }
      }
      if (meterNam) publishBlockPeaks(0, namPeaks);
      if (meterCabinet) publishBlockPeaks(cabinetIndex, cabinetPeaks);
    };

    updatePitch();
    const auto renderHostRate = [&](std::size_t frames, auto source, auto sink) {
      const auto render = [&](std::size_t count, auto chainSource, auto chainSink) {
        if (referenceDelay_.empty()) {
          renderChain(count, chainSource, chainSink);
        } else {
          renderChain(count, chainSource, [&](std::size_t i, float left, float right) {
            const auto due = referenceDelay_[referenceDelayPosition_];
            referenceDelay_[referenceDelayPosition_] = {left, right};
            if (++referenceDelayPosition_ == referenceDelay_.size()) referenceDelayPosition_ = 0;
            chainSink(i, due[0], due[1]);
          });
        }
      };
      if (convertRate_) {
        chainRate_.process(frames, source,
            [&](const float* input, float* wet, float* wetRight, std::size_t chainFrames) {
              render(chainFrames, [&](std::size_t i) { return input[i]; },
                     [&](std::size_t i, float l, float r) { wet[i] = l; wetRight[i] = r; });
            }, sink);
      } else {
        render(frames, source, sink);
      }
    };
    if (!pitch_.isRunning()) {
      renderHostRate(output.num_samples(), gateInput, writeOutput);
    } else {
      for (std::size_t offset = 0; offset < output.num_samples(); offset += pitchScratch_.size()) {
        const auto frames = std::min(pitchScratch_.size(), output.num_samples() - offset);
        for (std::size_t i = 0; i < frames; ++i) pitchScratch_[i] = gateInput(offset + i);
        pitch_.process(std::span<float>(pitchScratch_).first(frames));
        renderHostRate(frames, [&](std::size_t i) { return pitchScratch_[i]; },
                       [&](std::size_t i, float l, float r) { writeOutput(offset + i, l, r); });
      }
    }
    if (toneActive && !stereoImage) toneStack_.syncMono();
    if (meterAudio) {
      const auto channels = std::min<std::size_t>(output.num_channels(), stereoImage ? 2 : 1);
      for (std::size_t channel = 0; channel < channels; ++channel)
        accumulatePeak(outputMeterPeaks_[channel],
            peakOf(output.channel_ptr(channel), output.num_samples()));
      outputMetersStereo_.store(stereoImage, std::memory_order_relaxed);
      if (output.num_samples() > 0) {
        const auto seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        callbackLoadPercent_.store(static_cast<float>(100.0 * seconds * pitchRate_ / output.num_samples()),
                                   std::memory_order_relaxed);
      }
    }
    if (capture) {
      auto& row = capture.block();
      row.after = captureDelivery(*read.rig);
      row.endNs = captureNow();
      row.endTicks = a2::machTicks();
    }
    // The provider's path state belongs to the audio thread. Publish only a
    // generation after this callback has actually delivered live GPU audio;
    // the export worker must never inspect that path itself.
    if (captureExportEnabled_.load(std::memory_order_relaxed) &&
        !captureExportSuspended_.load(std::memory_order_relaxed) && read.rig->hasA2Gpu) {
      const auto delivery = capture ? capture.block().after : captureDelivery(*read.rig);
      observeCaptureExportDelivery(*read.rig, delivery, armedAtEntry);
    }
  }

#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
  void setA2CallbackClockForTest(std::uint64_t first, std::uint64_t step) noexcept {
    testA2CallbackStep_.store(step, std::memory_order_relaxed);
    testA2CallbackClock_.store(first, std::memory_order_relaxed);
  }
#endif

private:
  friend struct RenderShadowReport;
  friend struct NamStageTestAccess;
  void updatePitch() noexcept {
    const auto& [power, amount, step, tonality, windowControl, mix] = pitchControls_;
    const bool enabled = power.get() >= .5f;
    pitch_.setEnabled(enabled);
    const auto currentLatency = pitchLatency_.load(std::memory_order_relaxed);
    // Hold the active window and latency while the delayed signal fades out.
    if (!enabled && (pitch_.isRunning() || currentLatency == 0)) return;
    const auto window = PitchStage::windowFromIndex(static_cast<int>(std::lround(windowControl.get() * 3)));
    if (enabled) {
      const float semitones = PitchStage::decodeSemitones(amount.get());
      const float cutoff = tonality.get();
      pitch_.setParams({step.get() >= .5f ? std::round(semitones) : semitones,
                        cutoff < 1.f ? 1000.f * std::pow(20.f, cutoff) : 0.f, window, mix.get()});
    }
    const int latency = enabled ? PitchStage::latencySamples(window, pitchRate_) : 0;
    if (currentLatency != latency) {
      pitchLatency_.store(latency, std::memory_order_relaxed);
      flag_latency_changed();
    }
  }

  static float balanceGain(float balance, std::size_t channel) {
    const float trimDb = (balance - .5f) * (channel == 0 ? -24.f : 24.f);
    return std::pow(10.f, trimDb / 20.f);
  }

  static void accumulatePeak(std::atomic<float>& meter, float peak) noexcept {
    // Only the audio thread raises a peak. A reader can only consume it
    // and reset to zero. If that happens between the load and store, the
    // higher peak belongs to the next reading. No retry on the audio thread.
    static_assert(std::atomic<float>::is_always_lock_free);
    if (peak > meter.load(std::memory_order_relaxed))
      meter.store(peak, std::memory_order_relaxed);
  }

  TunerInput tuner_;
  BlockSpectrum blockSpectrum_;
  std::atomic<unsigned> meterReaders_{0};
  std::atomic<float> callbackLoadPercent_{0};
  std::atomic<float> inputMeterPeak_{0};
  std::array<std::atomic<float>, 2> outputMeterPeaks_{};
  std::atomic<bool> stereoOutput_{true}, outputMetersStereo_{false};
  std::atomic<bool> branchedRouting_{false};

  struct BlockMeter {
    std::atomic<unsigned> readers{0};
    std::atomic<float> input{0};
    std::atomic<float> output{0};
  };
  std::array<BlockMeter, maxBlocks> blockMeters_;

  bool blockMeterRequested(std::size_t index) const noexcept {
    return blockMeters_[index].readers.load(std::memory_order_relaxed) != 0;
  }
  void publishBlockPeaks(std::size_t index, MeterPeaks peaks) noexcept {
    accumulatePeak(blockMeters_[index].input, peaks.input);
    accumulatePeak(blockMeters_[index].output, peaks.output);
  }

  template<typename Sample>
  static float peakOf(const Sample* data, std::size_t count) noexcept {
    float peak = 0;
    for (std::size_t i = 0; i < count; ++i)
      peak = std::max(peak, std::abs(static_cast<float>(data[i])));
    return peak;
  }

  // Count samples at the chain rate, independently of host callback boundaries.
  static constexpr std::size_t restoreGainFrames = ChainRate::baseRate * 0.05;
  static constexpr std::size_t restoreWetFrames = ChainRate::baseRate * 0.025;

  using AssetBytes = std::shared_ptr<const std::vector<uint8_t>>;

  // An editor may lock an identity across an edit. It must never become
  // the last owner of a DSP, worker or stream lease.
  struct AssetIdentity {};
  template<typename Stage>
  struct Asset {
    AssetBytes bytes;
    std::shared_ptr<const AssetIdentity> identity = std::make_shared<AssetIdentity>();
    Stage stage;
    std::size_t startupFrames = restoreGainFrames;
    float startupOutputGain = 1.0f;
    float startupNormalization = 1.0f;
    float startupWet = 0.0f;
    // Control only. Rig copies share a source, a replacement provider does not.
    bool a2LateCounted = false;
    // No older rig can still report a late block that uses up the limit. Until
    // then the limit also stops a healthy provider, afterwards it plays on.
    bool a2Settled = false;
  };

  using ModelAsset = std::shared_ptr<Asset<NamStage>>;
  using IrAsset = std::shared_ptr<Asset<CabinetStage>>;
  using BlockAsset = std::variant<ModelAsset, IrAsset>;
  static constexpr uint32_t branchRoute = 1;
  static constexpr uint32_t branchFromRightRoute = 2;
  static constexpr uint32_t invertLeftRoute = 4;
  static constexpr uint32_t invertRightRoute = 8;
  static constexpr uint32_t alignRoute = 16;
  static constexpr uint32_t mergeRoute = 32;
  static constexpr uint32_t mergeFromRightRoute = 64;
  static constexpr uint32_t storedPanRoute = 128;
  static constexpr uint32_t leftInputRoute = 0x100;
  struct Block {
    BlockAsset asset;
    BlockSettings settings{};
    BlockNames names;
    float inputGain = 1.0f;
    float outputGain = 1.0f;
    std::shared_ptr<const BlockEq> eq;
    std::shared_ptr<BlockEq::History> eqHistory;
    ChainLane lane = ChainLane::left;
    // Control metadata only. Bypass remembers the delay, never the node.
    bool a2Delay = false;
    // Publish a failed promotion with the rig, never through the playing
    // reserve. Refusal names are static and are cleared on preparation.
    std::string_view a2RetryFailure{};
    a2::ObservedBlock::Token a2Observation = 0;
    a2::HostCells a2Cells{};

    bool waitingForShape() const noexcept {
      if (!settings.enabled || !a2Delay || !a2RetryFailure.empty() || !isA2()) return false;
      const auto& stage = std::get<ModelAsset>(asset)->stage;
      // A stopped provider still owns a lease. Only a fresh delayed
      // reserve can promote, never the stopped node itself.
      if (stage.a2Prepared()) return false;
      return stage.a2PreparationReason() == "waiting_host_shape" ||
             (a2Cells.measured && a2Cells.any && stage.latencySamples() > 0 &&
              !stage.a2ProviderActive());
    }

    bool isA2() const noexcept {
      const auto model = std::get_if<ModelAsset>(&asset);
      return model && (*model)->stage.gpuEligibility() == GpuEligibility::A2;
    }
  };

  struct Rig {
    std::vector<Block> blocks;
    Asset<NamStage>* nam = nullptr;
    Asset<CabinetStage>* cabinet = nullptr;
    Asset<CabinetStage>* stereoStartIr = nullptr;
    bool simple = true;
    bool compact = true;
    bool normalizeNam = false;
    // GPU support is built in. Only an explicit selection or a saved GPU
    // preference opts in. Preserve tagless projects until the first choice.
    bool gpuRequested = false;
    bool legacyCpuState = false;
    int gpuChainSamples = 0;
    bool hasA2Gpu = false;
    std::uint64_t captureGeneration = 0;
    // The late limit when the edit that builds this rig began. Control only.
    bool a2AtLimit = false;
    uint32_t route = 0;
    float mergeOffset = .5f;
    LanePan pan;
    bool tailHasNam = false;
    uint64_t restoreGeneration = 0;

    void summarize();
    bool hasA2Position(const Block& candidate) const noexcept {
      return std::ranges::count_if(blocks, [&](const Block& sibling) {
        return &sibling != &candidate && sibling.settings.enabled && sibling.a2Delay;
      }) < a2::a2TimingLaneCapacity;
    }
    void updateGpuDelay() noexcept;
  };

  // Only a prepared GPU delay or its headless reference needs to suppress
  // undelayed taps. A saved preference alone leaves the CPU restore fade intact.
  bool useSerialGpuStartup(const Rig& rig) const noexcept {
    return !rig.route && (rig.gpuChainSamples > 0 || !referenceDelay_.empty());
  }

  // The audio writer invalidates a confirmed shape before reading the rig.
  // Cancel any outstanding claim on the pointer itself, and exclude claims
  // started between that cancellation and the observation reset. No callback
  // mutex, wait or retry. A promotion that wins first is an active provider
  // and follows the usual stop policy when the next shape no longer matches.
  class PublishedRig {
    static constexpr std::uintptr_t pending = 1, quiet = 2;
    static_assert(alignof(Rig) >= 4 && std::atomic<std::uintptr_t>::is_always_lock_free);
    static_assert(std::atomic<bool>::is_always_lock_free);
    static std::uintptr_t bits(Rig* rig) noexcept { return reinterpret_cast<std::uintptr_t>(rig); }
    std::atomic<std::uintptr_t> value_;
    std::atomic<bool> invalidating_{false};
  public:
    explicit PublishedRig(Rig* rig) noexcept : value_(bits(rig)) {}
    void store(Rig* rig) noexcept { value_.store(bits(rig)); }
    Rig* load() noexcept {
      // A returning reader cancels only an idle swap. Ordinary promotions
      // still accept a concurrent callback of the confirmed size.
      auto value = value_.load();
      if (value & quiet) value = value_.fetch_and(~quiet);
      return reinterpret_cast<Rig*>(value & ~(pending | quiet));
    }
    void invalidate(auto reset) noexcept {
      invalidating_.store(true);
      value_.fetch_and(~pending);
      reset();
      invalidating_.store(false);
    }
    a2::ObservedBlock::Token observe(a2::ObservedBlock& host, int count, bool valid,
                                     bool transportChanged = false) noexcept {
      const auto shape = host.current();
      if (valid && shape && count == a2::ObservedBlock::frames(shape)) return shape;
      if (!shape) return host.observe(count, valid && !transportChanged);
      invalidate([&] { host.observe(count, valid && !transportChanged); });
      return 0;
    }
    // Control operations are serialized by rigMutex_. Only the callback
    // can clear this claim while the generation is being checked.
    bool promote(Rig* next, auto stillCurrent, bool idle = false) noexcept {
      const auto bit = idle ? quiet : pending;
      auto claim = value_.fetch_or(bit) | bit;
      if (invalidating_.load() || !stillCurrent()) {
        value_.fetch_and(~bit);
        return false;
      }
      return value_.compare_exchange_strong(claim, bits(next));
    }
  };

  a2::CallbackWindow::Delivery captureDelivery(const Rig& rig) const noexcept {
    a2::CallbackWindow::Delivery delivery;
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
    if (testCaptureHealthyDelivery_.load(std::memory_order_relaxed)) {
      delivery.gpuBlocks = 1;
      delivery.live = true;
      const auto side = testCaptureCounterSide_.load(std::memory_order_relaxed);
      const auto call = testCaptureDeliveryCalls_.fetch_add(1, std::memory_order_relaxed);
      if (side == 0 || side == 1 + static_cast<int>(call & 1)) {
        delivery.fallbackBlocks = testCaptureFallbackBlocks_.load(std::memory_order_relaxed);
        delivery.dropouts = testCaptureDropouts_.load(std::memory_order_relaxed);
        delivery.protectedCpuBlocks = testCaptureProtectedCpuBlocks_.load(std::memory_order_relaxed);
      }
      return delivery;
    }
#endif
    if (rig.hasA2Gpu && rig.blocks.size() == 1)
      if (const auto* model = std::get_if<ModelAsset>(&rig.blocks.front().asset))
        delivery = (*model)->stage.a2CallbackDelivery();
    delivery.dropouts = gpuProtection_.dropouts.load(std::memory_order_relaxed);
    // Keep the lifetime count separate from the current stage's delivery mode.
    delivery.protectedCpuBlocks = gpuProtection_.protectedCpuBlocks.load(std::memory_order_relaxed);
    return delivery;
  }

  void observeCaptureExportDelivery(const Rig& rig, a2::CallbackWindow::Delivery delivery,
                                    std::uint64_t armedAtEntry) noexcept {
    const auto ready = delivery.live && delivery.gpuBlocks > 0 && !delivery.protectedAudio;
    if (!ready && armedAtEntry != 0 &&
        captureExportArmedGeneration_.load(std::memory_order_acquire) == armedAtEntry)
      callbackWindow_.markFailed();
    captureExportReadyGeneration_.store(ready ? rig.captureGeneration : 0, std::memory_order_release);
  }

  struct RigRead {
    explicit RigRead(Processor& owner) : processor(owner) {
      processor.readers_.fetch_add(1);
      rig = processor.published_.load();
    }
    ~RigRead() { processor.readers_.fetch_sub(1); }
    RigRead(const RigRead&) = delete;
    RigRead& operator=(const RigRead&) = delete;

    Processor& processor;
    Rig* rig;
  };

  void cancelA2Capture();
  enum class A2CaptureTake { Manual, Worker, Lifecycle, Deadline };
  bool armA2CaptureImpl(std::uint64_t earliestNs, std::uint64_t expectedGeneration,
                        std::chrono::steady_clock::time_point deadline,
                        bool* publishedForWorker = nullptr);
  std::unique_ptr<A2Capture> takeA2CaptureImpl(bool includePartial,
      std::chrono::steady_clock::time_point deadline, std::uint64_t expectedTicket,
      A2CaptureTake disposition);
  void prepareRig(double rate, int frames, int conversionLatency);
  void prepareRestoredRig(Rig& rig, bool preset);
  void inheritControlEq(Block& block, const Block& previous) const;
  void prepareBlock(const Rig& owner, Block& block, bool gpuRequested, const Block* previous = nullptr,
                    bool waitForShape = false);
  void loadAsset(std::vector<uint8_t> bytes, bool isModel, bool append,
                 std::optional<CatalogReplaceTarget> replace = {}, BlockNames names = {});
  void installBlock(BlockAsset asset, bool append, const std::optional<CatalogReplaceTarget>& replace,
                    BlockNames names, float initialModelSize = 0.0f);
  struct SavedBlock {
    AssetBytes bytes;
    BlockSettings settings;
    BlockNames names;
    bool model;
    ChainLane lane;
    bool a2Delay;
  };
  struct ChainSnapshot {
    std::vector<SavedBlock> blocks;
    uint32_t route = 0;
    float mergeOffset = .5f;
    LanePan pan;
    bool hasA2DelayMap = false;
  };
  enum class RigChange { transient, edit, routing, restore, preset, history };

  using HistoryKey = std::pair<std::size_t, std::size_t>;

  bool setBlockSettingsLocked(std::size_t index, BlockSettings settings);
  void publishRig(std::unique_ptr<Rig> rig, RigChange change = RigChange::transient,
                  std::optional<HistoryKey> key = {});
  void exchangeRig(std::unique_ptr<Rig> rig);
  bool reclaimRetired(bool wait);
  bool retryA2(const std::bitset<maxBlocks>& pending, a2::ObservedBlock::Token shape) noexcept;
  static constexpr auto a2IdleLimit = std::chrono::milliseconds(500);
  static constexpr auto a2IdlePoll = a2IdleLimit / 2;
  static constexpr unsigned a2LateLimit = 3;
  NamStage::IdleAction observeA2Stop(const Block& block) noexcept;
  void accountA2LateStops() noexcept;
  void beginA2Edit(Rig& rig) noexcept;
  bool serviceA2ControlAt(std::chrono::steady_clock::time_point now);
  bool parkA2(std::uint64_t callbacks, bool playing = false) noexcept;
  a2::ObservedBlock::Token controlShape() const noexcept {
    // A confirmed shape persists while idle. Never reset audio-owned state
    // from control, and never start a worker on pre-pause callbacks alone.
    if (a2ParkedAt_ && a2Callbacks_.load() - *a2ParkedAt_ < 4) return 0;
    return observedBlock_.current();
  }
  void scheduleA2Observation() noexcept;
  void stopA2Observation() noexcept;
  void stopA2CaptureExport() noexcept;
  void queueA2CaptureExport(std::unique_ptr<A2Capture> capture) noexcept;
  void runA2CaptureExport() noexcept;
  void writeA2CaptureExport(std::unique_ptr<const A2Capture> capture) noexcept;
  void finishA2CaptureExportWorker() noexcept;
  static std::optional<HistoryKey> continuousEditKey(std::size_t index, const BlockSettings& before,
                                                     const BlockSettings& after);
  bool restoreRigState(std::span<const uint8_t> bytes, RigChange change);
  ChainSnapshot captureChain() const;
  static void retainHistory(std::vector<ChainSnapshot>& history, ChainSnapshot snapshot);
  bool stepHistory(bool redo);
  bool removeBlockLocked(std::size_t index);
  void updateTail();
  int gpuHostLatency() const;
  void updateLatency();
  void renderSerial(const Rig& rig, std::span<float> primary, std::span<float> secondary,
                    float targetDb, bool meterAudio, std::optional<ChainLane> lane = {},
                    bool stereoOpened = false);

  // Control operations publish whole rigs. Retire the previous owners on the
  // control side, after every callback that could have loaded them has left.
  mutable std::mutex rigMutex_;
  std::vector<ChainSnapshot> undo_;
  std::vector<ChainSnapshot> redo_;
  std::optional<HistoryKey> lastHistoryKey_;
  std::chrono::steady_clock::time_point lastHistoryEdit_{};
  std::unique_ptr<Rig> rig_ = std::make_unique<Rig>();
  std::vector<std::unique_ptr<Rig>> retired_;
  // Control only, indexed by rig_->blocks. Never retain a reserve or its lease.
  std::bitset<maxBlocks> deferredA2_;
  PublishedRig published_{rig_.get()};
  std::atomic<unsigned> readers_{0};
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
  void (*testBeforeParkPublish_)(void*) = nullptr;
  void* testParkContext_ = nullptr;
  std::atomic<std::uint64_t> testA2CallbackClock_{0}, testA2CallbackStep_{0};
#endif
  std::atomic<int> tailSamples_{0};
  std::atomic<int> latency_{0};
  GpuRigProtection gpuProtection_;
  a2::CallbackWindow callbackWindow_;
  std::atomic<std::uint64_t> captureEntryNs_{0};
  std::unique_ptr<A2Capture> activeCapture_; // Control only, guarded by rigMutex_.
  int captureExportDirectoryFd_ = -1; // Retained trusted directory, never reopened by pathname.
  std::string captureExportFormat_;
  std::int64_t captureExportInstanceId_ = 0;
  std::atomic<bool> captureExportEnabled_{false};
  // 0 unset, 1 manual capture, 2 automatic exporter. Mode is fixed per instance.
  std::atomic<std::uint8_t> captureExportMode_{0};
  std::atomic<std::uint64_t> captureExportOwnedTicket_{0};
  std::atomic<std::uint64_t> captureExportReadyGeneration_{0};
  std::atomic<std::uint64_t> captureExportArmedGeneration_{0};
  std::atomic<bool> captureExportSuspended_{false};
  std::atomic<A2Capture*> captureExportPending_{nullptr}; // One ownership transfer via exchange.
  std::atomic<bool> captureExportConsumerRunning_{false};
  std::atomic<bool> captureExportStop_{false};
  std::thread captureExportThread_;
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
  // All pause decisions share one word. Its CAS orders expiry classes exactly
  // while also arbitrating each release against that pause's expiry.
  enum class TestPauseState : std::uint8_t { Idle, Requested, Reached, Released, Expired };
  static constexpr unsigned testPauseFirstClassShift = 24;
  static constexpr std::uint64_t testPauseMask(int kind) noexcept { return 7ull << (kind * 3); }
  static constexpr TestPauseState testPauseState(std::uint64_t word, int kind) noexcept {
    return static_cast<TestPauseState>((word >> (kind * 3)) & 7);
  }
  static constexpr std::uint64_t testPauseWithState(
      std::uint64_t word, int kind, TestPauseState state) noexcept {
    return (word & ~testPauseMask(kind)) | (static_cast<std::uint64_t>(state) << (kind * 3));
  }
  std::atomic<std::uint64_t> testCapturePauseWord_{0};
  void testSetCapturePause(int kind, bool pause) noexcept {
    if (kind < 1 || kind > 7) std::abort();
    auto current = testCapturePauseWord_.load(std::memory_order_acquire);
    for (;;) {
      const auto state = testPauseState(current, kind);
      if (pause && state != TestPauseState::Idle) std::abort(); // Single use: no stale reached flag.
      if (!pause && state != TestPauseState::Requested && state != TestPauseState::Reached) return;
      const auto next = testPauseWithState(current, kind,
          pause ? TestPauseState::Requested : TestPauseState::Released);
      if (testCapturePauseWord_.compare_exchange_weak(current, next,
                                                      std::memory_order_acq_rel)) return;
    }
  }
  bool testCapturePauseExpired() const noexcept {
    return testCapturePauseExpiredClass() != 0;
  }
  int testCapturePauseExpiredClass() const noexcept {
    return static_cast<int>((testCapturePauseWord_.load(std::memory_order_acquire) >>
                             testPauseFirstClassShift) & 7);
  }
  template <typename Predicate>
  bool testA2CapturePause(Predicate&& paused, std::atomic<bool>& reached, int kind) noexcept {
    const auto budget = testCapturePauseBudget_.load(std::memory_order_acquire);
    auto current = testCapturePauseWord_.load(std::memory_order_acquire);
    for (;;) {
      if (testPauseState(current, kind) != TestPauseState::Requested)
        return testPauseState(current, kind) != TestPauseState::Expired;
      const auto next = testPauseWithState(current, kind, TestPauseState::Reached);
      if (testCapturePauseWord_.compare_exchange_weak(current, next,
                                                      std::memory_order_acq_rel)) break;
    }
    reached.store(true, std::memory_order_release);
    for (int i = 0; i < budget; ++i) {
      if (!paused()) { testSetCapturePause(kind, false); return true; }
      if (testPauseState(testCapturePauseWord_.load(std::memory_order_acquire), kind) ==
          TestPauseState::Released) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (!paused()) { testSetCapturePause(kind, false); return true; }
    current = testCapturePauseWord_.load(std::memory_order_acquire);
    for (;;) {
      if (testPauseState(current, kind) != TestPauseState::Reached)
        return testPauseState(current, kind) != TestPauseState::Expired;
      auto next = testPauseWithState(current, kind, TestPauseState::Expired);
      if (((current >> testPauseFirstClassShift) & 7) == 0)
        next |= static_cast<std::uint64_t>(kind) << testPauseFirstClassShift;
      if (testCapturePauseWord_.compare_exchange_weak(current, next,
                                                      std::memory_order_acq_rel)) break;
    }
    testCaptureBarrierExpired_.store(true, std::memory_order_release);
    if (auto* observer = testCaptureBarrierExpiredObserver_.load(std::memory_order_acquire))
      observer->store(true, std::memory_order_release);
    return false;
  }
  std::atomic<int> testCaptureExportFault_{0};
  std::atomic<int> testCaptureExportCaught_{0};
  std::atomic<int> testCaptureDeadlineVerdictSeen_{0}; // 1 preserved, 2 changed.
  std::atomic<bool> testCaptureArmPause_{false}, testCaptureArmReached_{false};
  std::atomic<bool> testCaptureWorkerArmed_{false}, testCaptureWorkerAttempted_{false},
      testCaptureWorkerReconciled_{false};
  std::atomic<bool> testCaptureAfterQueuePause_{false}, testCaptureAfterQueueReached_{false};
  std::atomic<std::chrono::steady_clock::duration::rep> testCaptureArmDeadlineTicks_{0};
  std::atomic<int> testCaptureGraceMs_{0};
  std::atomic<bool> testCaptureHealthyDelivery_{false};
  std::atomic<std::uint64_t> testCaptureFallbackBlocks_{0}, testCaptureDropouts_{0},
      testCaptureProtectedCpuBlocks_{0};
  std::atomic<int> testCaptureCounterSide_{0}; // 0 both, 1 before, 2 after.
  mutable std::atomic<std::uint64_t> testCaptureDeliveryCalls_{0};
  std::atomic<bool> testCapturePostArmPause_{false}, testCapturePostArmReached_{false};
  std::atomic<bool> testCaptureBeforePublishPause_{false}, testCaptureBeforePublishReached_{false};
  std::atomic<bool> testCaptureBeforePublishRefused_{false};
  std::atomic<bool> testCaptureWriterPause_{false}, testCaptureWriterReached_{false};
  std::atomic<bool> testCaptureTakeRetryPause_{false}, testCaptureTakeRetryReached_{false};
  std::atomic<std::chrono::steady_clock::duration::rep> testCaptureTakeNowTicks_{0},
      testCaptureTakeDeadlineTicks_{0};
  std::atomic<bool> testCaptureTakeClockUsed_{false};
  std::atomic<int> testCaptureWorkerLoopPauseMode_{0}; // 1 before any snapshot, 2 once armed.
  std::atomic<bool> testCaptureWorkerLoopReached_{false};
  std::atomic<std::chrono::steady_clock::duration::rep> testCaptureWorkerDeadlineSeenTicks_{0};
  std::atomic<int> testCapturePostAcquireDeadlineCount_{0}, testCapturePostAcquireDetachCount_{0},
      testCaptureGraceTakeCount_{0}, testCaptureGraceSawWritingCount_{0},
      testCaptureGraceSuccessfulTakeCount_{0};
  std::atomic<bool> testCaptureBarrierExpired_{false};
  std::atomic<std::atomic<bool>*> testCaptureBarrierExpiredObserver_{nullptr};
  std::atomic<int> testCapturePauseBudget_{2000};
  std::atomic<std::uint64_t> testCaptureTakeSequence_{0}, testCaptureContendedTakeSequence_{0},
      testCaptureClassifiedTakeSequence_{0}, testCaptureExpiredTakeSequence_{0};
  std::atomic<int> testCaptureArmTryLockFailures_{0}, testCaptureArmStartedBeforeDeadline_{0};
  std::atomic<int> testCaptureTakeTryLockFailures_{0};
#endif
  std::uint64_t captureGeneration_ = 0;
  double rigRate_ = 48000.0;
  int rigFrames_ = 128;
  int conversionLatency_ = 0;
  bool rigPrepared_ = false;
#if (defined(T3K_HAS_A2_MEASURED_TIMING_APPROVALS) && T3K_HAS_A2_MEASURED_TIMING_APPROVALS) || \
    (defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF)
  bool observeHost_ = true;
#else
  bool observeHost_ = false;
#endif
  a2::ObservedBlock observedBlock_;
  std::atomic<std::uint64_t> a2Callbacks_{0};
  std::optional<std::uint64_t> a2ParkedAt_;
  std::uint64_t a2LastCount_ = 0;
  unsigned a2LateStops_ = 0; // Per processor activation, under rigMutex_.
  std::chrono::steady_clock::time_point lastA2Callback_{}; // Audio writer only.
  std::chrono::steady_clock::time_point a2IdleSince_{};
  std::mutex observationMutex_;
  std::condition_variable observationWake_;
  bool observationPending_ = false, observationWatch_ = false, observationStop_ = false;
  std::thread observationThread_;
  bool convertRate_ = false;
  std::string preferencesPath_;
  ChainRate chainRate_;
  std::vector<std::array<float, 2>> referenceDelay_;
  std::size_t referenceDelayPosition_ = 0;
  std::array<float, 256> chainScratch_{}, rightScratch_{};

  static float gain(float value) { return std::pow(10.0f, levelDb(value) * 0.05f); }

  pulp::state::ParamReader inputLevel_;
  pulp::state::ParamReader outputLevel_;
  pulp::state::ParamReader gateThreshold_, gateEnabled_, gateRelease_, gateHold_, gateRange_;
  pulp::state::ParamReader targetLoudness_;
  pulp::state::ParamReader toneBass_, toneMid_, toneTreble_, toneEnabled_;
  SpreadStage spread_;
  MergeStage merge_;
  LanePanStage lanePan_;
  bool mergePrepared_ = false;
  std::array<pulp::state::ParamReader, spreadControlCount> spreadControls_;
  pulp::state::ParamReader outputBalance_;
  std::array<pulp::signal::SmoothedValue<float>, 2> imageBalance_;
  float appliedBalance_ = .5f;
  PitchStage pitch_;
  std::vector<float> pitchScratch_;
  std::array<pulp::state::ParamReader, controls.size() - imageControlCount> pitchControls_;
  std::array<std::atomic<bool>, 2> laneSolo_{};
  std::array<pulp::signal::SmoothedValue<float>, 2> laneAudibility_;
  std::atomic<int> pitchLatency_{0};
  double pitchRate_ = 48000;
  NoiseGate gate_;
  ToneStack toneStack_;
  float lastGateRelease_ = -1.0f;
  float gateReleaseMs_ = 50.0f;
  bool gateWasEnabled_ = false;
  float dcB0_ = 1.0f;
  float dcA1_ = 0.0f;
  std::array<float, 2> dcDelay_{};
  uint64_t lastRestoreGeneration_ = 0;
  int restoreFadeSamples_ = 1;
  int restoreFadeRemaining_ = 0;
  int rampSamples_ = 1;
  int remaining_ = 0;
  float outputGain_ = 1.0f;
  float outputTarget_ = 1.0f;
  float outputStep_ = 0.0f;
};

}  // namespace t3k

std::unique_ptr<pulp::format::Processor> createTone3000();
std::unique_ptr<pulp::format::Processor> createTone3000Vst3();
std::unique_ptr<pulp::format::Processor> createTone3000Au();
std::unique_ptr<pulp::format::Processor> createTone3000Clap();
std::unique_ptr<pulp::format::Processor> createTone3000Aax();
std::unique_ptr<pulp::format::Processor> createTone3000Standalone();
