#pragma once

#include <NAM/dsp.h>
#include <NAM/get_dsp.h>
#include <json.hpp>
#include <algorithm>
#include <pulp/gpu_audio/gpu_audio_transport.hpp>
#include <pulp/gpu_audio/gpu_neural_model.hpp>
// The CPU reserve uses the local A2Model shape on every SDK. Only
// A2GpuPreparation below requires the calibrated provider API.
#include "GpuEligibility.hpp"
#if T3K_HAS_A2_CALIBRATION_APPROVALS && !T3K_HAS_A2_PROVIDER_API
#error "A2 calibration records require the calibrated Pulp provider API"
#endif
#if T3K_HAS_A2_PROVIDER_API
#include "A2GpuPreparation.hpp"
#include "A2Worker.hpp"
#endif
#include <pulp/runtime/crypto.hpp>
#include <pulp/runtime/trace.hpp>

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <span>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace t3k {

// Older A1-only SDKs (including the desktop portability pin) have neither
// the timing type nor the timed transport overload.
#if T3K_HAS_A2_PROVIDER_API
using NamBlockTiming = pulp::gpu_audio::GpuAudioCallbackTiming;
#else
struct NamBlockTiming {};
#endif

// One audio writer per processor. A rig edit may replace any or all of its
// stages, so only the host's prepare may re-arm GPU delivery.
struct GpuRigProtection {
  static_assert(std::atomic<uint64_t>::is_always_lock_free);
  std::atomic<uint64_t> dropouts{0}, protectedCpuBlocks{0};

  void reset() noexcept {
    dropouts.store(0, std::memory_order_relaxed);
    protectedCpuBlocks.store(0, std::memory_order_relaxed);
  }
};

// Optional instrumentation is bound before preparation. The rig checker owns
// the observer until after the node and its CPU kernel have been destroyed.
struct NamShadowObserver {
  virtual bool beforeProcess() noexcept = 0;
  virtual void afterProcess() noexcept = 0;
  virtual void beforeA2Block(const NamBlockTiming&) noexcept {}
  // After a stop the transport only runs the CPU shadow.
  virtual void beforeA2ShadowBlock(const NamBlockTiming&, bool /*offline*/) noexcept {}
  // The worker of a retired node was asked to stop, and may still finish a block.
  virtual void stoppingWorker() noexcept {}
  virtual void startingTeardown() noexcept = 0;
  virtual void finishedTeardown() noexcept = 0;
protected:
  ~NamShadowObserver() = default;
};

struct NamCpuKernelState {
  nam::DSP* dsp = nullptr;
  double sampleRate = 48000.0;
  int maxBufferSize = 128;
  std::vector<NAM_SAMPLE> input;
  std::vector<NAM_SAMPLE> output;
  NamShadowObserver* observer = nullptr;
};

#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
// Supplied only by the standalone handoff fixture, which has no transport.
enum class TestParkPoint { replay, claimed, published };
void testParkPoint(TestParkPoint);
bool submitTestA2Block(NamCpuKernelState&, const float* input, float* wet) noexcept;
std::uint64_t testShadowInputDrops(const NamCpuKernelState&) noexcept;
bool testShadowPlayed(const NamCpuKernelState&) noexcept;
#endif

// This owner is the first base so its state outlives the neural node base
// during destruction. The SDK may still invoke the kernel callbacks while the
// node base tears down its worker and provider.
struct NamCpuKernelStateOwner {
  explicit NamCpuKernelStateOwner(std::unique_ptr<NamCpuKernelState> state)
      : state_(std::move(state)) {}
  NamCpuKernelStateOwner(const NamCpuKernelStateOwner&) = delete;
  NamCpuKernelStateOwner& operator=(const NamCpuKernelStateOwner&) = delete;
  ~NamCpuKernelStateOwner() {
    if (state_->observer) state_->observer->finishedTeardown();
  }

  std::unique_ptr<NamCpuKernelState> state_;
};

inline bool prepareNamCpu(void* raw) noexcept {
  auto* state = static_cast<NamCpuKernelState*>(raw);
  if (!state || !state->dsp) return false;
  try {
    state->dsp->Reset(state->sampleRate, state->maxBufferSize);
    return true;
  } catch (...) {
    return false;
  }
}

inline void processNamCpu(void* raw, const float* input, float* output,
                          uint32_t frames) noexcept {
  auto* state = static_cast<NamCpuKernelState*>(raw);
  if (!state || !state->dsp || !input || !output) return;
  PULP_TRACE_SCOPE_NAMED("gpu", "tone3000_nam_cpu_shadow");
  if (frames > state->input.size() || frames > state->output.size()) {
    std::fill_n(output, frames, 0.0f);
    return;
  }
  try {
    for (uint32_t index = 0; index < frames; ++index)
      state->input[index] = static_cast<NAM_SAMPLE>(input[index]);
    NAM_SAMPLE* inputs[]{state->input.data()};
    NAM_SAMPLE* outputs[]{state->output.data()};
    state->dsp->process(inputs, outputs, static_cast<int>(frames));
    for (uint32_t index = 0; index < frames; ++index)
      output[index] = static_cast<float>(state->output[index]);
  } catch (...) {
    std::fill_n(output, frames, 0.0f);
  }
}

inline void resetNamCpu(void* raw) noexcept {
  auto* state = static_cast<NamCpuKernelState*>(raw);
  if (!state || !state->dsp) return;
  try {
    state->dsp->Reset(state->sampleRate, state->maxBufferSize);
  } catch (...) {
  }
}

// One calibrated setup from the caller. No guessed provider dimensions.
struct A2RuntimeConfig {
  uint32_t lead{}, slots{}, maxInflight{}, ring{};

  constexpr bool valid() const noexcept {
    constexpr auto blocks = std::numeric_limits<int>::max() / A2Model::blockSize;
    return lead && lead < blocks && slots >= 2 && slots <= 64 &&
           maxInflight && maxInflight <= slots &&
           ring > lead && ring - lead >= std::max(2u, maxInflight);
  }
};

class GpuNam final : private NamCpuKernelStateOwner,
                     private pulp::gpu_audio::GpuNeuralRealtimeNode {
  static constexpr uint32_t quantum = 128;
  static constexpr uint32_t lead = 2;
  static constexpr uint32_t capacity = 16;

public:
  static constexpr int blockSize = quantum;
  static constexpr int latency = (lead + 1) * quantum;
  struct Delivery {
    uint64_t gpu_blocks = 0, cpu_fallback_blocks = 0;
  };
  using ShadowPolicy = pulp::gpu_audio::GpuNeuralRealtimeNode::ShadowPolicy;

  ~GpuNam() override {
    // The observer may need to release a parked shadow before we can join.
    if (state_->observer) state_->observer->startingTeardown();
#if T3K_HAS_A2_PROVIDER_API
    // Direct resets can skip stopWorker(). Its last pump still calls into
    // this node, so finish it before any of the members start destruction.
    worker_.stop();
#endif
  }

  // Control thread, once no callback can reach this node. Join the worker, so
  // that its last completion is in the status. The node itself, and with it
  // the status, lives on until destruction.
  void stopWorker() noexcept {
    if (state_->observer) state_->observer->stoppingWorker();
#if T3K_HAS_A2_PROVIDER_API
    worker_.stop();
#endif
    transport_.release();
  }

private:
  friend class NamStage;
  friend struct NamStageTestAccess;
  friend struct RenderShadowReport;

  // A new A2 engine needs real input history as well as transport lead.
  // Round the validated causal convolutions and head up to whole blocks.
  static constexpr std::size_t historyBlocks = [] {
    std::size_t samples = A2Model::headKernel - 1;
    for (std::size_t i = 0; i < A2Model::kernels.size(); ++i)
      samples += (A2Model::kernels[i] - 1) * A2Model::dilations[i];
    return (samples + quantum - 1) / quantum;
  }();

  // The delayed reserve must resume with the same causal history as the
  // playing model. Only A2 stores these due inputs. The audio writer never
  // waits or runs an extra model. Atomic slots let control warm a replacement
  // even if playback returns. The rig exchange rejects any such overlap.
  struct ResumeHistory {
    static_assert(std::atomic<float>::is_always_lock_free);
    static_assert(std::atomic<std::size_t>::is_always_lock_free);
    std::array<std::atomic<float>, historyBlocks * quantum> due{};
    std::atomic<std::size_t> next{0};

    void append(const float* samples, std::size_t count) noexcept {
      auto cursor = next.load(std::memory_order_relaxed);
      for (std::size_t i = 0; i < count; ++i) {
        due[cursor].store(samples[i], std::memory_order_relaxed);
        if (++cursor == due.size()) cursor = 0;
      }
      next.store(cursor, std::memory_order_release);
    }

    void replay(nam::DSP& reserve) const {
      // next is the oldest due sample. A simultaneous writer can mix
      // generations here, but the reader count, callback ticket and quiet
      // publication claim in parkA2 discard that replacement before use.
      auto cursor = next.load(std::memory_order_acquire);
      std::array<NAM_SAMPLE, quantum> input, output;
      NAM_SAMPLE* in[]{input.data()};
      NAM_SAMPLE* out[]{output.data()};
      for (std::size_t block = 0; block < historyBlocks; ++block) {
        for (auto& sample : input) {
          const auto value = due[cursor].load(std::memory_order_relaxed);
          sample = std::isfinite(value) ? value : 0.0f;
          if (++cursor == due.size()) cursor = 0;
        }
        reserve.process(in, out, quantum);
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
        if (block == 0) testParkPoint(TestParkPoint::replay);
#endif
      }
    }
  };

  // One audio writer, even across rig publications. Only control copies
  // ownership. Neither a provider nor a shadow worker touches this state.
  struct InputHistory {
    std::vector<std::array<float, quantum>> inputs;
    std::vector<float> dry;
    std::unique_ptr<ResumeHistory> resume;
    std::size_t write = 0, position = 0, dryPosition = 0, padding = 0;
  };

  struct Delay {
    Delay() : history(std::make_shared<InputHistory>()) {}
    Delay(const Delay& previous, std::unique_ptr<nam::DSP> next)
        : history(previous.history), reserve(std::move(next)) {}

    const std::shared_ptr<InputHistory> history;
    std::unique_ptr<nam::DSP> reserve;
  };

  // The same length for an A1 model, whose layers vary. Its heads are 1x1.
  // A model without history still needs one block to change over.
  static std::size_t historyBlocksOf(const GpuWaveNetModel& model) {
    std::uint64_t samples = 0;
    for (const auto& layer : model.layers)
      for (const auto dilation : layer.dilations) samples += std::uint64_t{layer.kernel - 1} * dilation;
    return static_cast<std::size_t>(std::max<std::uint64_t>(1, (samples + quantum - 1) / quantum));
  }

  static std::unique_ptr<NamCpuKernelState> makeCpuState(nam::DSP& cpu, NamShadowObserver* observer) {
    auto cpuState = std::make_unique<NamCpuKernelState>();
    cpuState->dsp = &cpu;
    cpuState->observer = observer;
    cpuState->sampleRate = 48000.0;
    cpuState->maxBufferSize = static_cast<int>(quantum);
    cpuState->input.resize(quantum);
    cpuState->output.resize(quantum);
    return cpuState;
  }

  static pulp::gpu_audio::GpuNeuralCpuKernel makeKernel(NamCpuKernelState& state) {
    pulp::gpu_audio::GpuNeuralCpuKernel cpuKernel{
        .state = &state, .prepare = prepareNamCpu,
        .process = processNamCpu, .reset = resetNamCpu};
    if (state.observer) {
      cpuKernel.process = [](void* raw, const float* in, float* out, uint32_t frames) noexcept {
        auto& probe = *static_cast<NamCpuKernelState*>(raw)->observer;
        if (probe.beforeProcess()) processNamCpu(raw, in, out, frames);
        else std::fill_n(out, frames, 0.0f);
        probe.afterProcess();
      };
    }
    return cpuKernel;
  }

  // Allocate on the control thread. The adapter consumes one additional
  // quantum beyond the fixed delay of the prepared transport.
  bool startTransport(uint32_t leadBlocks, uint32_t ring, bool worker) {
    if (!transport_.prepare(this, {.ring_blocks = ring, .run_worker_thread = worker,
                                   .wake_on_write = true}) ||
        transport_.latency_samples() != leadBlocks * quantum)
      return false;
    prepareDelay(leadBlocks);
    return true;
  }

#if T3K_HAS_A2_PROVIDER_API
  // The time constraint must be granted before the transport is prepared,
  // because that decides which thread drives it. Without the grant the SDK's
  // worker runs and applies its own priority check.
  bool startOwnTransport(uint32_t leadBlocks, uint32_t ring, A2Worker::Policy policy) {
    constexpr std::uint64_t blockNs = 1'000'000'000ULL * quantum / A2Model::sampleRate;
    const bool realtime = worker_.start(blockNs, policy, a2_ ? "tone3000.a2.worker" : "tone3000.a1.worker");
    workerMode_ = realtime ? A2WorkerMode::realtime : A2WorkerMode::sdk_fallback;
    if (!startTransport(leadBlocks, ring, !realtime)) return false;
    worker_.begin(this, [](void* node) noexcept { static_cast<GpuNam*>(node)->workerStep(); });
    return true;
  }

  // An offline render drives the transport on its own thread. The SDK's worker
  // yields to it under a lock that pump() does not take, so ours does the same.
  // False means that it yielded.
  bool workerStep() noexcept {
    std::lock_guard turn(workerTurn_);
    if (offlineRender_.load(std::memory_order_acquire)) return false;
    transport_.pump();
    return true;
  }

  // Call before each process_offline(). Only an offline host waits here, for a
  // step already in progress. The next realtime block gives the turn back.
  void yieldWorker() noexcept {
    std::lock_guard turn(workerTurn_);
    offlineRender_.store(true, std::memory_order_relaxed);
  }
#endif

  void prepareDelay(uint32_t leadBlocks) {
    priming_ = leadBlocks;
    auto& history = *delay_->history;
    history.inputs.resize(leadBlocks + 1);
    history.dry.resize(history.inputs.size() * quantum);
    history.padding = history.dry.size();
    if (a2_) history.resume = std::make_unique<ResumeHistory>();
  }

  // Share only input history and phase across a tier edit. The new tier's
  // reserve renders the due samples while its transport builds real history.
  // A retry of that same tier also keeps its already playing reserve.
  void continueDelay(std::shared_ptr<Delay> delay) noexcept {
    delay_ = std::move(delay);
    path_ = Path::Handoff;
    priming_ += historyBlocks;
    deliveryReady_.store(false, std::memory_order_relaxed);
  }

  void continueTier(const GpuNam& previous) {
    continueDelay(std::make_shared<Delay>(*previous.delay_, std::move(delay_->reserve)));
  }

  bool prepareReserve(const nlohmann::json& document, std::size_t index = 0) {
    // Select the exact validated child before even constructing its DSP.
    // Prewarming a container first would warm its default (last) sibling.
    const auto& selected = document.at("architecture") == "SlimmableContainer"
        ? document.at("config").at("submodels").at(index).at("model") : document;
    auto& reserve = delay_->reserve;
    reserve = nam::get_dsp(selected);
    if (!reserve || reserve->NumInputChannels() != 1 || reserve->NumOutputChannels() != 1)
      return false;
    reserve->ResetAndPrewarm(48000.0, quantum);
    return true;
  }

  // Replacing a protected model must not restart the provider, borrow
  // the playing DSP or change the delay seen by the host.
  static std::unique_ptr<GpuNam> delayedCpu(std::span<const uint8_t> bytes, uint32_t leadBlocks,
                                            std::size_t selected, NamShadowObserver* observer,
                                            bool keepA2History = true) {
    auto state = std::make_unique<NamCpuKernelState>();
    state->observer = observer;
    auto delayed = std::unique_ptr<GpuNam>(new GpuNam(Config{}, std::move(state)));
    delayed->reserveOnly_ = true;
    if (!delayed->prepareReserve(nlohmann::json::parse(bytes.begin(), bytes.end()), selected))
      return {};
    delayed->prepareDelay(leadBlocks);
    if (keepA2History) delayed->delay_->history->resume = std::make_unique<ResumeHistory>();
    return delayed;
  }

  static std::unique_ptr<GpuNam> create(std::span<const uint8_t> bytes, nam::DSP& cpu,
                                        std::string_view& problem,
                                        ShadowPolicy shadowPolicy, bool runTransportWorker,
                                        NamShadowObserver* observer, bool preserveGpuDelay,
                                        uint32_t leadBlocks = lead
#if T3K_HAS_A2_PROVIDER_API
                                        , A2Worker::Policy workerPolicy = A2Worker::setTimeConstraint
#endif
                                        ) {
    using namespace pulp::gpu_audio;
    const auto model = describeGpuModel(bytes);
    problem = gpuEligibilityText(model.eligibility);
    if (model.eligibility != GpuEligibility::Eligible) return {};

    if (preserveGpuDelay) {
      auto delayed = delayedCpu(bytes, leadBlocks, 0, observer, false);
      if (!delayed) problem = "CPU reserve preparation failed";
      return delayed;
    }
    auto cpuState = makeCpuState(cpu, observer);
    const auto cpuKernel = makeKernel(*cpuState);
    const auto artifactSha = pulp::runtime::sha256_hex(bytes.data(), bytes.size());

    GpuWaveNetSession::Config gpuSession;
    gpuSession.descriptor = model.descriptor();
    gpuSession.weights = model.weights;
    gpuSession.slots = capacity;
    gpuSession.completion_policy = GpuWaveNetCompletionPolicy::TimedWaitAny;
    gpuSession.completion_wait_ns = 250'000;

    GpuNeuralModelRequest request;
    request.family = NeuralFamily::WaveNet;
    request.manifest = {
        .model_id = "tone3000-nam",
        .architecture = "nam.wavenet",
        .model_version = "0.5",
        .artifact_id = artifactSha,
        .artifact_sha256 = artifactSha,
        .license = "NAM",
        .runtime = "nam",
        .artifact_size_bytes = bytes.size(),
        .sample_rate_hz = 48000,
        .redistributable = false,
        .local_research = true};
    request.block_size = quantum;
    request.channel_kernels = std::span<const GpuNeuralCpuKernel>(&cpuKernel, 1);
    request.wavenet_gpu = &gpuSession;
    request.gpu_max_inflight = 4;
    auto modelResult = make_gpu_neural_model(request);
    if (!modelResult) {
      problem = "GPU model preparation failed";
      return {};
    }

    Config setup;
    setup.family = NeuralFamily::WaveNet;
    setup.model = std::move(modelResult.model);
    setup.channels = 1;
    setup.lead_blocks = leadBlocks;
    setup.capacity = capacity;
    setup.max_inflight = 4;
    setup.prewarm_blocks = (std::max(0, cpu.GetPrewarmSamples()) + quantum - 1) / quantum;
    setup.completion_service_wait_ns = 250'000;
    setup.miss_policy = MissPolicy::CpuFallback;
    setup.shadow_policy = shadowPolicy;
    setup.shadow_queue_blocks = capacity;
    auto gpu = std::unique_ptr<GpuNam>(new GpuNam(std::move(setup), std::move(cpuState)));
    // The neural node can successfully prepare a degraded, CPU-only model.
    // Keep that case on the stage's ordinary zero-latency CPU path.
    if (!gpu->prepare() || !gpu->gpu_kernel_available()) {
      switch (gpu->gpu_unavailable_reason()) {
        case GpuAudioUnavailableReason::NoAdapter: problem = "No compatible GPU adapter"; break;
        case GpuAudioUnavailableReason::NoDeviceLayer: problem = "GPU backend is unavailable"; break;
        case GpuAudioUnavailableReason::DeviceInitFailed:
          problem = "GPU audio provider could not initialize"; break;
        case GpuAudioUnavailableReason::SoftwareAdapterOnly:
        case GpuAudioUnavailableReason::ForcedSoftware: problem = "Only a software GPU adapter is available"; break;
        case GpuAudioUnavailableReason::DisabledByEnv:
        case GpuAudioUnavailableReason::ForcedUnavailable: problem = "GPU audio is disabled by configuration"; break;
        default: problem = "GPU model preparation failed"; break;
      }
      return {};
    }
    // The worker owns the borrowed DSP and can be stalled inside process().
    // Never wait for it or try to take its state on the audio thread.
    if (!gpu->prepareReserve(nlohmann::json::parse(bytes.begin(), bytes.end()))) {
      problem = "CPU reserve preparation failed";
      return {};
    }
    gpu->warmBlocks_ = historyBlocksOf(model);
#if T3K_HAS_A2_PROVIDER_API
    // A test that drives the transport itself passes false.
    const bool started = runTransportWorker
        ? gpu->startOwnTransport(leadBlocks, capacity, workerPolicy)
        : gpu->startTransport(leadBlocks, capacity, false);
#else
    const bool started = gpu->startTransport(leadBlocks, capacity, runTransportWorker);
#endif
    if (!started) {
      problem = "GPU audio transport preparation failed";
      return {};
    }
    problem = {};
    return gpu;
  }

public:
#if T3K_HAS_A2_PROVIDER_API
  // The caller selects the CPU tier before entry. On success the worker
  // borrows that DSP until destruction. On refusal this adapter is gone
  // before the caller resets its own zero-delay CPU path.
  static std::unique_ptr<GpuNam> createA2(
      std::span<const uint8_t> bytes, float modelSize, nam::DSP& cpu,
      pulp::gpu_audio::GpuA2HostSetup host,
      const pulp::gpu_audio::GpuA2CalibrationResult& calibration, A2RuntimeConfig runtime,
      std::string_view& problem, pulp::gpu_audio::GpuA2Refusal& refusal,
      NamShadowObserver* observer = nullptr,
      A2Worker::Policy workerPolicy = A2Worker::setTimeConstraint) noexcept {
    using namespace pulp::gpu_audio;
    const auto reject = [&](GpuA2Refusal why) -> std::unique_ptr<GpuNam> {
      refusal = why == GpuA2Refusal::None ? GpuA2Refusal::ProviderUnavailable : why;
      problem = explainA2Status({true, false, refusal}).detail;
      return {};
    };
    if (!runtime.valid() || cpu.NumInputChannels() != 1 || cpu.NumOutputChannels() != 1 ||
        cpu.GetExpectedSampleRate() != A2Model::sampleRate)
      return reject(GpuA2Refusal::WrongModelOrSlots);
    try {
      auto state = makeCpuState(cpu, observer);
      const auto kernel = makeKernel(*state);
      std::size_t selected = 0;
      auto result = makeA2Request(bytes, modelSize, kernel, host, calibration,
                                  runtime.slots, runtime.maxInflight, &selected);
      if (!result)
        return reject(result.error == GpuNeuralModelError::ShapeMismatch
                          ? GpuA2Refusal::WrongModelOrSlots : GpuA2Refusal::ProviderUnavailable);

      Config setup;
      setup.family = NeuralFamily::Custom;
      setup.model = std::move(result.model);
      setup.channels = 1;
      setup.lead_blocks = runtime.lead;
      setup.capacity = runtime.ring;
      setup.max_inflight = runtime.maxInflight;
      setup.prewarm_blocks = std::max(8u, (std::max(0, cpu.GetPrewarmSamples()) + quantum - 1) / quantum);
      setup.miss_policy = MissPolicy::CpuFallback;
      setup.shadow_policy = ShadowPolicy::Worker;
      setup.shadow_queue_blocks = runtime.ring;
      auto gpu = std::unique_ptr<GpuNam>(new GpuNam(std::move(setup), std::move(state)));
      gpu->a2_ = true;
      const bool prepared = gpu->prepare();
      const auto initial = gpu->a2Status();
      if (!prepared || !a2Running(initial) ||
          !gpu->gpu_kernel_available() || !gpu->cpu_fallback_prepared())
        return reject(initial.refusal);
      if (!gpu->prepareReserve(nlohmann::json::parse(bytes.begin(), bytes.end()), selected) ||
          !gpu->startOwnTransport(runtime.lead, runtime.ring, workerPolicy))
        return reject(GpuA2Refusal::ProviderUnavailable);
      // Worker startup itself can revoke admission, e.g. no audio priority.
      const auto running = gpu->a2Status();
      if (!a2Running(running)) return reject(running.refusal);
      // Immutable after publication. A timed CPU diagnostic can also have
      // a2_ set, but it never passed provider and worker admission.
      gpu->a2Activated_ = true;
      problem = {};
      refusal = GpuA2Refusal::None;
      return gpu;
    } catch (const nlohmann::json::exception&) {
      return reject(GpuA2Refusal::WrongModelOrSlots);
    } catch (...) {
      return reject(GpuA2Refusal::ProviderUnavailable);
    }
  }

  // Fixed at preparation. A stopped stream keeps the mode it ran with.
  [[nodiscard]] A2WorkerMode workerMode() const noexcept { return workerMode_; }
  // An A1 stream must not count as an A2 worker.
  [[nodiscard]] A2WorkerMode a2WorkerMode() const noexcept { return a2_ ? workerMode_ : A2WorkerMode::none; }

  static bool a2Running(const pulp::gpu_audio::GpuA2Status& status) noexcept {
    static_assert(std::atomic<pulp::gpu_audio::GpuA2Refusal>::is_always_lock_free);
    return status.requested && status.gpu_active &&
           status.refusal == pulp::gpu_audio::GpuA2Refusal::None;
  }

  [[nodiscard]] pulp::gpu_audio::GpuA2Status a2Status() const noexcept {
    if (!a2_) return {};
    auto status = a2_status();
    if (a2Running(status) && a2Protected_.load(std::memory_order_relaxed))
      return {true, false, pulp::gpu_audio::GpuA2Refusal::DeliveryStopped};
    return status;
  }
#endif

  // Audio writer only. Call before the first offline or invalid slice, even
  // if it completes no model block. Drain only the already-staged wet tail.
  // The next due input is still in the ring at the original delay. From that
  // boundary the reserve owns the stream until a new node is prepared.
  void stopA2Delivery() noexcept {
    if (a2_) a2Protected_.store(true, std::memory_order_relaxed);
  }

  void stopA2ForSchedule() noexcept {
    // Sample the raw provider *before* the first local stop. An untimed
    // shadow block can subsequently cause NoCallbackTiming. An earlier
    // fault must never acquire permission to restart from a host event.
    a2StoppedByHost_.store(a2CanSubmit(), std::memory_order_release);
    stopA2Delivery();
  }

  // Audio writer only. Applies to the shadow after a stop.
  void setOffline(bool offline) noexcept { offline_ = offline; }

#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
  NamShadowObserver* observerForTest() const noexcept { return state_->observer; }
  void revokeA2DeliveryForTest() noexcept {
    a2Protected_.store(true, std::memory_order_relaxed);
  }
  [[nodiscard]] bool a2DeliveryActiveForTest() const noexcept {
    return testProviderActive_.load(std::memory_order_relaxed) &&
           !a2Protected_.load(std::memory_order_relaxed);
  }
#endif

  [[nodiscard]] int latencySamples() const noexcept { return static_cast<int>(delay_->history->dry.size()); }
  [[nodiscard]] std::size_t startupPadding() const noexcept { return delay_->history->padding; }
  // Audio thread only. A replacement can inherit an in-progress quantum.
  [[nodiscard]] bool continuingReserve() const noexcept { return path_ == Path::Handoff; }
  [[nodiscard]] std::size_t pendingFrames() const noexcept { return delay_->history->position; }
  [[nodiscard]] std::size_t blocksDue(std::size_t frames) const noexcept {
    return frames / quantum + (pendingFrames() + frames % quantum) / quantum;
  }

  // Every input quantum replaces the oldest one in the delay line. On a
  // protected stage consume its due samples before overwriting them. Each
  // callback renders at most its own frame count on the reserve, even when
  // a quantum boundary or a dropout falls inside the callback.
  void processBlock(const NAM_SAMPLE* input, NAM_SAMPLE* output, std::size_t frames,
                    GpuRigProtection& protection,
                    NamBlockTiming timing = {}) noexcept {
    auto& delay = *delay_->history;
    bool playedProtectedWetTail = false;
    // Only here can we know whether any reader played the interim rig.
    // An immediate retry with no prior audio needs only normal priming.
    if (path_ == Path::Handoff && delay.padding == delay.dry.size()) {
      priming_ -= historyBlocks;
      path_ = Path::Priming;
      deliveryReady_.store(true, std::memory_order_release);
    } else if (path_ == Path::Handoff && reserveOnly_ && !delay.padding) {
      // A warm CPU-only replacement owns the very first due quantum.
      path_ = Path::Protected;
    }
#if T3K_HAS_A2_PROVIDER_API
    if (a2_) timing = checkedTiming(timing, blocksDue(frames));
#endif
    for (std::size_t offset = 0; offset < frames;) {
      const auto count = std::min(quantum - delay.position, frames - offset);
      auto* slot = delay.inputs[delay.write].data() + delay.position;
      const bool reserveOutput = usingReserve() || (path_ == Path::Handoff && !delay.padding);
      playedProtectedWetTail |= a2_ && queuedWetTail(path_,
          a2Protected_.load(std::memory_order_relaxed), reserveOutput);
      if (reserveOutput) {
        if (!renderReserve(slot, output + offset, count)) {
          std::fill_n(output + offset, count, 0.0f);
          if (!dropout_) protection.dropouts.fetch_add(1, std::memory_order_relaxed);
          dropout_ = true;
        }
      } else {
        std::copy_n(wet_.data() + delay.position, count, output + offset);
        // The shadow plays while the reserve builds its history on the same
        // due samples. No callback renders more than its own frame count.
        if (path_ == Path::Warming) {
          const bool rendered = renderReserve(slot, warmOutput_.data(), count);
          // A failed slice leaves a hole, so count one full history again.
          if (!rendered) warming_ = warmBlocks_ + 1;
          if (bridge_ != Bridge::None) playBridge(output + offset, count, rendered);
        }
      }
      if (delay.resume) delay.resume->append(slot, count);
      std::copy_n(input + offset, count, slot);
      offset += count;
      delay.padding -= std::min(delay.padding, count);
      delay.position += count;
      if (delay.position == quantum) {
        const float* in[]{delay.inputs[delay.write].data()};
        processQuantum({in, 1, quantum}, protection, static_cast<float>(output[offset - 1]),
                       takeBlockTiming(timing));
        delay.position = 0;
      }
    }
    // Only after the shadow has filled the reserve is its DSP safe to carry
    // forward. From here this node stays on that reserve for its lifetime.
    if (path_ == Path::Protected && !delay.padding && !dropout_ &&
        !reserveRunning_.load(std::memory_order_relaxed))
      reserveRunning_.store(true, std::memory_order_release);
    // The last warming quantum can switch the next block to the reserve
    // after this block has already played its queued wet tail. Publish the
    // played path for UI readers without racing their read against path_.
    reportedPath_.store(playedProtectedWetTail ? Path::Warming : path_,
                        std::memory_order_release);
  }

  float delayDry(float sample) noexcept {
    auto& delay = *delay_->history;
    const auto out = std::exchange(delay.dry[delay.dryPosition], sample);
    if (++delay.dryPosition == delay.dry.size()) delay.dryPosition = 0;
    return out;
  }

  // A late worker mirror or a draining submission is not a live path.
  // Preserve all completion and delivery history for diagnostics. The SDK
  // rejects a CPU provider that still names a GPU epoch.
  static void reportCpu(pulp::gpu_audio::GpuAudioStatus& status) noexcept {
    using namespace pulp::gpu_audio;
    status.selected_engine = GpuAudioEngine::Cpu;
    status.provider = GpuAudioProvider::Cpu;
    if (status.provider_state != GpuAudioProviderState::Unavailable)
      status.provider_state = GpuAudioProviderState::Degraded;
    status.epoch = 0;
    status.delivery_epoch_active = false;
    status.gpu_kernel_available = false;
  }

  // A busy transport may have no coherent health mirror on this read.
  // Take the mode and all shadow diagnostics from the same node snapshot.
  // Never infer GPU readiness or count the inaudible handoff as fallback.
  static void reportShadow(pulp::gpu_audio::GpuAudioStatus& status,
                           const pulp::gpu_audio::GpuAudioStatus& node,
                           std::uint64_t audibleFallbacks) noexcept {
    status.shadow_mode = node.shadow_mode;
    status.shadow_inline_cost_pct = node.shadow_inline_cost_pct;
    status.shadow_model_differs = node.shadow_model_differs;
    status.shadow_late_blocks = node.shadow_late_blocks;
    status.shadow_double_miss_blocks = node.shadow_double_miss_blocks;
    status.shadow_delivered_blocks = status.fallback_blocks = audibleFallbacks;
  }

  auto transportStatus() const noexcept {
    if (reserveOnly_) {
      pulp::gpu_audio::GpuAudioStatus cpu{};
      cpu.selected_engine = pulp::gpu_audio::GpuAudioEngine::Cpu;
      return cpu;
    }
    auto status = transport_.status_snapshot();
    // A concurrent publication can leave the first read empty. Retry once
    // on this diagnostic path, never invent a live engine from old data.
    if (status.selected_engine == pulp::gpu_audio::GpuAudioEngine::Unknown)
      status = transport_.status_snapshot();
    const auto node = status_snapshot();
    reportShadow(status, node, audibleDelivery(node.shadow_delivered_blocks).cpu_fallback_blocks);
#if T3K_HAS_A2_PROVIDER_API
    if (a2_ && !a2Running(a2Status())) {
      // Keep the shadow mode. The shadow still plays while the reserve warms,
      // and the SDK rejects shadow counts that name no shadow.
      reportCpu(status);
    }
#endif
    return status;
  }
  Delivery delivery() const noexcept {
    if (reserveOnly_) return {};
    return audibleDelivery(status_snapshot().shadow_delivered_blocks);
  }

private:
  Delivery audibleDelivery(uint64_t substitutions) const noexcept {
    if (!deliveryReady_.load(std::memory_order_acquire)) return {};
    // These are lifetime delivery counts. Stopping the adapter never erases
    // earlier deliveries. New reserve output is tracked separately on the rig.
    // Older transports count silent double misses as fallbacks. The node
    // counts actual substitutions, the transport excludes rejected views.
    const auto delivery = transport_.delivery_snapshot();
    const auto after = [](uint64_t count, uint64_t skipped) { return count - std::min(count, skipped); };
    return {after(delivery.gpu_blocks, hidden_.gpu_blocks),
            after(std::min<uint64_t>(delivery.cpu_fallback_blocks, substitutions), hidden_.cpu_fallback_blocks)};
  }

  // While warming, a missing block is played by the reserve. It fades in from
  // the last sample, and the next block that arrives fades it out again.
  enum class Bridge { None, In, Hold, Out };
  enum class Path { Priming, Handoff, Live, Warming, Transition, Protected };
  static bool queuedWetTail(Path path, bool stopped, bool reserveOutput) noexcept {
    return stopped && !reserveOutput && (path == Path::Live || path == Path::Warming);
  }
  bool usingReserve() const noexcept { return path_ == Path::Transition || path_ == Path::Protected; }

  // Submit the current block's promise before advancing the local cursor.
  // The cross-slice continuity check keeps its own last-block snapshot.
  static NamBlockTiming takeBlockTiming(NamBlockTiming& timing) noexcept {
    const auto current = timing;
#if T3K_HAS_A2_PROVIDER_API
    if (timing.blocks_after) --timing.blocks_after;
#endif
    return current;
  }

  // Whether the block just staged was missed. All counts are cumulative.
  bool missedDelivery(const auto& node) noexcept {
    const auto delivery = transport_.delivery_snapshot();
    if constexpr (requires { { node.shadow_double_miss_blocks() } noexcept; }) {
      priorDoubleMisses_ = node.shadow_double_miss_blocks();
    } else if (delivery.cpu_fallback_blocks != priorFallbacks_) {
      // SDK 1.319 records every double miss as a transport fallback. Only
      // on that path read its bounded, allocation-free node snapshot. The
      // callback writes the counter. The worker's mirror can lag indefinitely.
      priorFallbacks_ = delivery.cpu_fallback_blocks;
      priorDoubleMisses_ = node.status_snapshot().shadow_double_miss_blocks;
    }
    const auto misses = delivery.invalid_blocks + delivery.silence_blocks + priorDoubleMisses_;
    return std::exchange(priorMisses_, misses) != misses;
  }

  // A full queue drops a shadow input, and the SDK then restarts the shadow
  // without history. The block that plays now entered it a whole delay line
  // ago. A block from the GPU stays exact. Call once for each staged block.
  // The worker may restart much later, but it takes inputs in order and the
  // SDK plays only the result that carries the due sequence. So any result
  // from after the lost input already comes from the restarted shadow, and a
  // worker that lags is a miss. Counting blocks is enough, not resyncs.
  void trackShadow(std::uint64_t drops, bool played) noexcept {
    if (std::exchange(priorShadowDrops_, drops) != drops) shadowAge_ = 0;
    else if (shadowAge_ != SIZE_MAX) ++shadowAge_;
    staleShadow_ = played && shadowAge_ <= warmBlocks_ + delay_->history->inputs.size();
  }

  std::uint64_t shadowInputDrops(const auto& node) const noexcept {
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
    return testShadowInputDrops(*state_);
#else
    if constexpr (requires { { node.shadow_status() } noexcept; }) return node.shadow_status().shadow_input_dropped;
    else return 0;
#endif
  }

#if T3K_HAS_A2_PROVIDER_API
  // The caller supplies the first due block's timing on every call. Its
  // remaining count spans this stream's entire outer callback. Remember
  // the last due block so a split cannot restart or skip the countdown.
  NamBlockTiming checkedTiming(NamBlockTiming timing, std::size_t due) noexcept {
    if (!due) return {};
    const bool same = timing.callback_start_ns == lastTiming_.callback_start_ns;
    if (!timing.callback_start_ns || timing.callback_start_ns < lastTiming_.callback_start_ns ||
        !timing.min_callback_gap_ns ||
        timing.blocks_after >= timing.max_blocks_per_callback || due - 1 > timing.blocks_after ||
        (same && (!lastTiming_.blocks_after || timing.blocks_after != lastTiming_.blocks_after - 1 ||
                  timing.min_callback_gap_ns != lastTiming_.min_callback_gap_ns ||
                  timing.max_blocks_per_callback != lastTiming_.max_blocks_per_callback))) {
      // Give the SDK no deadline for this or any later slice with this stamp.
      // A missing or backdated stamp must not let the previous callback
      // reclaim a deadline by repeating its earlier count.
      lastTiming_ = {.callback_start_ns = std::max(lastTiming_.callback_start_ns,
                                                    timing.callback_start_ns)};
      return {};
    }
    lastTiming_ = timing;
    lastTiming_.blocks_after -= static_cast<uint32_t>(due - 1);
    return timing;
  }
#endif

  // An offline host waits for the shadow of a stopped stage.
  bool rendersOffline() const noexcept { return a2_ && offline_ && path_ == Path::Warming; }

  bool stageWet(const pulp::audio::BufferView<const float>& input,
                [[maybe_unused]] const NamBlockTiming& timing) noexcept {
    const bool delivered = stageBlock(input, timing);
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
    const bool shadowPlayed = path_ == Path::Warming || testShadowPlayed(*state_);
#else
    const auto played = transport_.delivery_snapshot().cpu_fallback_blocks;
    // The SDK does not count what an offline render delivers. After the stop
    // that is always the shadow.
    const bool shadowPlayed = std::exchange(priorShadowPlayed_, played) != played || rendersOffline();
#endif
    trackShadow(shadowInputDrops(static_cast<const GpuNeuralRealtimeNode&>(*this)), shadowPlayed);
    return delivered;
  }

  bool stageBlock(const pulp::audio::BufferView<const float>& input,
                  [[maybe_unused]] const NamBlockTiming& timing) noexcept {
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
    if (path_ == Path::Warming) state_->observer->beforeA2ShadowBlock(timing, rendersOffline());
    return submitTestA2Block(*state_, input.channel_ptr(0), wet_.data());
#else
    if (path_ == Path::Handoff && !priming_) {
      // This submission stages the first output we will actually use.
      // Save the discarded prefix. Publish it only if the submission succeeds.
      const auto skipped = transport_.delivery_snapshot();
      hidden_ = {skipped.gpu_blocks, skipped.cpu_fallback_blocks};
    }
    float* out[]{wet_.data()};
    pulp::audio::BufferView<float> wet(out, 1, quantum);
#if T3K_HAS_A2_PROVIDER_API
    if (a2_) {
      const bool offline = rendersOffline();
      if (state_->observer) {
        if (path_ == Path::Warming) state_->observer->beforeA2ShadowBlock(timing, offline);
        else state_->observer->beforeA2Block(timing);
      }
      // An offline host can outrun the shadow worker. The SDK then renders
      // the same shadow, with its history, on this thread.
      if (offline) {
        yieldWorker();
        transport_.process_offline(input, wet, quantum);
      } else {
        transport_.process(input, wet, quantum, timing);
        // The SDK is back on its realtime path. This never takes the lock.
        offlineRender_.store(false, std::memory_order_release);
        worker_.post();
      }
    } else
#endif
    {
      transport_.process(input, wet, quantum);
#if T3K_HAS_A2_PROVIDER_API
      worker_.post(); // does nothing beside the SDK's worker
#endif
    }
    return !missedDelivery(static_cast<const GpuNeuralRealtimeNode&>(*this));
#endif
  }

  // Check each due quantum, including a second one in the same callback.
  // Pulp's allocation-free node status reads the recovery latch directly.
  // The worker's transport mirror can lag, and priming has no deliveries yet.
  bool a2CanSubmit() const noexcept {
    if (a2Protected_.load(std::memory_order_relaxed)) return false;
    if (!a2Activated_) return true;
#if T3K_HAS_A2_PROVIDER_API
    return a2Running(a2_status());
#elif defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
    return testProviderActive_.load(std::memory_order_relaxed);
#else
    return false;
#endif
  }

  void processQuantum(const pulp::audio::BufferView<const float>& input,
                      GpuRigProtection& protection, float lastSample,
                      const NamBlockTiming& timing = {}) noexcept {
    auto& history = *delay_->history;
    if (++history.write == history.inputs.size()) history.write = 0;
    if (usingReserve()) {
      // Count only completed, healthy reserve quanta. The first missed
      // position is a dropout even if the reserve conceals all its samples.
      // A temporary capacity handoff also renders on a reserve. It is
      // not evidence that the rig's dropout guard has tripped.
      if (!dropout_ && (!reserveOnly_ || protection.dropouts.load(std::memory_order_relaxed)))
        protection.protectedCpuBlocks.fetch_add(1, std::memory_order_relaxed);
      dropout_ = false;
      path_ = Path::Protected;
      return;
    }
    if (path_ == Path::Warming) {
      // Never return to the provider here, even if it reports healthy again.
      // Any later stop is already satisfied: untimed blocks reach only the
      // shadow, and leaving it early would expose the cold reserve.
      // With its history complete the reserve continues the exact stream.
      if (!--warming_) path_ = Path::Protected;
      else continueWarming(stageWet(input, {}), lastSample, protection);
      return;
    }
    const bool tripped = reserveOnly_ || protection.dropouts.load(std::memory_order_relaxed) != 0 ||
                         (a2_ && !a2CanSubmit());
    bool missed = false;
    if (!tripped) {
      // A late GPU block is played by the shadow. Without its full history that
      // is as wrong as no block at all. A discarded handoff block is not heard.
      if (stageWet(input, timing) && (priming_ || !staleShadow_)) {
        if (priming_) --priming_;
        else {
          if (path_ == Path::Handoff) deliveryReady_.store(true, std::memory_order_release);
          path_ = Path::Live;
        }
        return;
      }
      // Even a rejected startup view is a dropout. Ordinary lead padding
      // above is not. Publish the failure before checking the startup delay.
      if (path_ != Path::Live) protection.dropouts.store(1, std::memory_order_relaxed);
      missed = true;
    }
    stopA2Delivery();
    if (path_ == Path::Live) {
      // Unless it lost an input, this stage's CPU shadow holds the full input
      // history, even if it was late for this block. Play the transport until
      // the reserve has it too.
      // An untimed A2 block is refused by the SDK before any GPU submission.
      // An A1 stage keeps its GPU for these last blocks.
      path_ = Path::Warming;
      warming_ = warmBlocks_;
      continueWarming(!missed && stageWet(input, {}), lastSample, protection);
      return;
    }
    if (path_ == Path::Handoff) {
      // No fade or fresh startup on a refused/missed handoff. The same
      // reserve is already rendering each due sample at the right phase.
      if (delay_->history->padding) {
        wet_.fill(0.0f);
      } else {
        dropout_ = missed;
        path_ = Path::Protected;
      }
      return;
    }
    if (priming_) {
      --priming_;
      wet_.fill(0.0f);
      return;
    }
    dropout_ = missed;
    transitionStart_ = lastSample;
    path_ = Path::Protected;
  }

  // Decide what plays the next block while warming, once it was staged.
  void continueWarming(bool delivered, float lastSample, GpuRigProtection& protection) noexcept {
    const bool onReserve = bridge_ == Bridge::In || bridge_ == Bridge::Hold;
    if (delivered && !staleShadow_) {
      bridge_ = onReserve ? Bridge::Out : Bridge::None;
    } else if (!delivered) {
      protection.dropouts.fetch_add(1, std::memory_order_relaxed);
      bridge_ = onReserve ? Bridge::Hold : Bridge::In;
      transitionStart_ = lastSample;
    } else {
      // The shadow lost an input. The reserve gets every one, so stay on it.
      // That is one more dropout, unless a missed block already counted.
      if (!onReserve) protection.dropouts.fetch_add(1, std::memory_order_relaxed);
      dropout_ = !onReserve;
      transitionStart_ = lastSample;
      path_ = onReserve ? Path::Protected : Path::Transition;
    }
  }

  void playBridge(NAM_SAMPLE* output, std::size_t count, bool rendered) noexcept {
    if (!rendered) {
      // The arrived block is already in the output. A missing one is silent
      // and was already counted.
      if (bridge_ != Bridge::Out) std::fill_n(output, count, 0.0f);
      return;
    }
    const float start = std::isfinite(transitionStart_) ? transitionStart_ : 0.0f;
    for (std::size_t i = 0; i < count; ++i) {
      const float reserve = static_cast<float>(warmOutput_[i]);
      const float fade = fadeAt(delay_->history->position + i);
      output[i] = bridge_ == Bridge::Hold ? reserve
                  : bridge_ == Bridge::In ? std::lerp(start, reserve, fade)
                                          : std::lerp(reserve, static_cast<float>(output[i]), fade);
    }
  }

  static float fadeAt(std::size_t position) noexcept {
    const float t = static_cast<float>(position) / (quantum - 1);
    return t * t * (3.0f - 2.0f * t);
  }

  bool renderReserve(const float* due, NAM_SAMPLE* output, std::size_t count) noexcept {
    for (std::size_t i = 0; i < count; ++i)
      reserveInput_[i] = std::isfinite(due[i]) ? due[i] : 0.0f;
    NAM_SAMPLE* source[]{reserveInput_.data()};
    NAM_SAMPLE* target[]{output};
    try {
      delay_->reserve->process(source, target, static_cast<int>(count));
    } catch (...) {
      return false;
    }
    // Prewarming lacks live history. Join the last live output once over
    // one quantum. A stage starting up has no earlier signal to join.
    const float start = std::isfinite(transitionStart_) ? transitionStart_ : 0.0f;
    for (std::size_t i = 0; i < count; ++i) {
      const float sample = static_cast<float>(output[i]);
      if (!std::isfinite(sample)) return false;
      if (path_ == Path::Transition) {
        output[i] = std::lerp(start, sample, fadeAt(delay_->history->position + i));
      } else {
        output[i] = sample;
      }
    }
    return true;
  }

  GpuNam(Config config, std::unique_ptr<NamCpuKernelState> cpuState)
      : NamCpuKernelStateOwner(std::move(cpuState)),
        GpuNeuralRealtimeNode(std::move(config)) {}

  std::shared_ptr<Delay> delay_ = std::make_shared<Delay>();
  std::array<NAM_SAMPLE, quantum> reserveInput_{};
  std::array<float, quantum> wet_{};
  std::array<NAM_SAMPLE, quantum> warmOutput_{};
  std::size_t priming_ = 0, warming_ = 0;
  // Blocks of input that make a cold reserve exact.
  std::size_t warmBlocks_ = historyBlocks;
  // Blocks since the shadow last lost an input. It starts prewarmed.
  std::size_t shadowAge_ = SIZE_MAX;
  std::uint64_t priorShadowDrops_ = 0, priorShadowPlayed_ = 0;
  bool staleShadow_ = false;
  Bridge bridge_ = Bridge::None;
  bool a2_ = false;
  bool a2Activated_ = false;
  bool offline_ = false;
#if T3K_HAS_A2_PROVIDER_API
  NamBlockTiming lastTiming_{};
#elif defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
  // Independent of the schedule and audio writer's protection latch.
  std::atomic<bool> testProviderActive_{true};
  std::atomic<bool> testDeadlineMissed_{false};
#endif
  static_assert(std::atomic<bool>::is_always_lock_free);
  std::atomic<bool> a2Protected_{false}, a2StoppedByHost_{false};
  std::atomic<bool> a2Paused_{false};       // audio writer only, a long pause before a callback
  std::atomic<bool> reserveRunning_{false}; // audio writer only, the reserve plays with its full history
  std::atomic<bool> a2AtLimit_{false}; // control writer only
  std::atomic<bool> deliveryReady_{true};
  Delivery hidden_{};
  Path path_ = Path::Priming;
  static_assert(std::atomic<Path>::is_always_lock_free);
  std::atomic<Path> reportedPath_{Path::Priming};
  float transitionStart_ = 0.0f;
  bool dropout_ = false;
  bool reserveOnly_ = false;
  uint64_t priorFallbacks_ = 0, priorDoubleMisses_ = 0, priorMisses_ = 0;
  pulp::gpu_audio::GpuAudioTransport transport_;
#if T3K_HAS_A2_PROVIDER_API
  std::mutex workerTurn_;
  std::atomic<bool> offlineRender_{false};
  A2WorkerMode workerMode_ = A2WorkerMode::none;
  A2Worker worker_; // Last, so that it joins before the transport it drives.
#endif
};

} // namespace t3k
