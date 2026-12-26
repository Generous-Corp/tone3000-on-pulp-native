#pragma once

#include <NAM/dsp.h>
#include <json.hpp>
#include <algorithm>
#include <pulp/gpu_audio/gpu_audio_transport.hpp>
#include <pulp/gpu_audio/gpu_neural_model.hpp>
#include "GpuEligibility.hpp"
#include <pulp/runtime/crypto.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <span>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pulp::gpu_audio {
using GpuAudioTransportTrialDeliveryFn =
    void (*)(void*, std::uint64_t, std::uint8_t, std::uint64_t, std::uint64_t,
             std::uint64_t) noexcept;
bool configure_gpu_audio_transport_trial_observer(
    GpuAudioTransport&, void*, GpuAudioTransportTrialDeliveryFn) noexcept;
} // namespace pulp::gpu_audio

namespace t3k {

struct NamCpuKernelState {
  nam::DSP* dsp = nullptr;
  double sampleRate = 48000.0;
  int maxBufferSize = 128;
  std::vector<NAM_SAMPLE> input;
  std::vector<NAM_SAMPLE> output;
  std::atomic<std::uintptr_t> processThread{0};
  std::atomic<uint64_t> processCalls{0};
  using ProcessGate = void (*)(void*) noexcept;
  std::atomic<ProcessGate> processGate{nullptr};
  void* processGateContext = nullptr;
};

inline std::uintptr_t namThreadToken() noexcept {
  // A thread-local object's address is a stable, nonzero identity for the
  // lifetime of that thread and cannot collide across simultaneously live
  // threads. Unlike std::hash<std::thread::id>, this does not rely on a
  // lossy or implementation-defined hash value for worker verification.
  static thread_local int token = 0;
  return reinterpret_cast<std::uintptr_t>(&token);
}

// This owner is the first base so its state outlives the neural node base
// during destruction. The SDK may still invoke the kernel callbacks while the
// node base tears down its worker and provider.
struct NamCpuKernelStateOwner {
  explicit NamCpuKernelStateOwner(std::unique_ptr<NamCpuKernelState> state)
      : state_(std::move(state)) {}
  NamCpuKernelStateOwner(const NamCpuKernelStateOwner&) = delete;
  NamCpuKernelStateOwner& operator=(const NamCpuKernelStateOwner&) = delete;
  ~NamCpuKernelStateOwner() = default;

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
  state->processThread.store(namThreadToken(), std::memory_order_relaxed);
  state->processCalls.fetch_add(1, std::memory_order_relaxed);
  if (const auto gate = state->processGate.load(std::memory_order_acquire))
    gate(state->processGateContext);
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

class GpuNam final : private NamCpuKernelStateOwner,
                     private pulp::gpu_audio::GpuNeuralRealtimeNode {
  static constexpr uint32_t quantum = 128;
  static constexpr uint32_t lead = 2;
  static constexpr uint32_t capacity = 16;

public:
  static constexpr int blockSize = quantum;
  static constexpr int latency = (lead + 1) * quantum;
  using Delivery = pulp::gpu_audio::GpuAudioTransport::DeliverySnapshot;
  using ShadowPolicy = pulp::gpu_audio::GpuNeuralRealtimeNode::ShadowPolicy;

  static std::unique_ptr<GpuNam> create(std::span<const uint8_t> bytes, nam::DSP& cpu,
                                        std::string_view& problem,
                                        ShadowPolicy shadowPolicy = ShadowPolicy::Worker,
                                        bool runTransportWorker = true) {
    using namespace pulp::gpu_audio;
    const auto model = describeGpuModel(bytes);
    problem = gpuEligibilityText(model.eligibility);
    if (model.eligibility != GpuEligibility::Eligible) return {};

    auto cpuState = std::make_unique<NamCpuKernelState>();
    cpuState->dsp = &cpu;
    cpuState->sampleRate = 48000.0;
    cpuState->maxBufferSize = static_cast<int>(quantum);
    cpuState->input.resize(quantum);
    cpuState->output.resize(quantum);
    GpuNeuralCpuKernel cpuKernel{
        .state = cpuState.get(), .prepare = prepareNamCpu,
        .process = processNamCpu, .reset = resetNamCpu};

    const auto artifactSha = pulp::runtime::sha256_hex(bytes.data(), bytes.size());
    const std::string modelId = "tone3000-nam";
    const std::string architecture = "nam.wavenet";
    const std::string modelVersion = "0.5";
    const std::string artifactId = artifactSha;
    const std::string license = "NAM";
    const std::string runtime = "nam";

    GpuWaveNetSession::Config gpuSession;
    gpuSession.descriptor = model.descriptor();
    gpuSession.weights = model.weights;
    gpuSession.slots = capacity;
    gpuSession.completion_policy = GpuWaveNetCompletionPolicy::TimedWaitAny;
    gpuSession.completion_wait_ns = 250'000;

    GpuNeuralModelRequest request;
    request.family = NeuralFamily::WaveNet;
    request.manifest = {
        .model_id = modelId,
        .architecture = architecture,
        .model_version = modelVersion,
        .artifact_id = artifactId,
        .artifact_sha256 = artifactSha,
        .license = license,
        .runtime = runtime,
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
    setup.lead_blocks = lead;
    setup.capacity = capacity;
    setup.max_inflight = 4;
    setup.prewarm_blocks = (std::max(0, cpu.GetPrewarmSamples()) + quantum - 1) / quantum;
    setup.completion_service_wait_ns = 250'000;
    setup.miss_policy = MissPolicy::CpuFallback;
    setup.shadow_policy = shadowPolicy;
    setup.shadow_queue_blocks = capacity;
    auto gpu = std::unique_ptr<GpuNam>(new GpuNam(std::move(setup), std::move(cpuState)));
    if (!gpu->prepare()) {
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
    if (!gpu->transport_.prepare(gpu.get(), {.ring_blocks = capacity,
                                            .run_worker_thread = runTransportWorker,
                                            .wake_on_write = true})) {
      problem = "GPU audio transport preparation failed";
      return {};
    }
    problem = {};
    return gpu;
  }

  // Each transport invocation emits the next quantum. The adapter consumes
  // that quantum on subsequent samples, independently of the host block size.
  float processSample(float sample) noexcept {
    audioThread_.store(namThreadToken(), std::memory_order_relaxed);
    const float output = wet_[position_];
    input_[position_++] = sample;
    if (position_ == quantum) {
      const float* in[]{input_.data()};
      float* out[]{wet_.data()};
      pulp::audio::BufferView<const float> input(in, 1, quantum);
      pulp::audio::BufferView<float> wet(out, 1, quantum);
      transport_.process(input, wet, quantum);
      position_ = 0;
    }
    return output;
  }

  float delayDry(float sample) noexcept {
    const auto out = std::exchange(dry_[dryPosition_], sample);
    dryPosition_ = (dryPosition_ + 1) % dry_.size();
    return out;
  }

  bool shadowWorkerObserved() const noexcept {
    const auto* state = state_.get();
    const auto calls = state ? state->processCalls.load(std::memory_order_relaxed) : 0;
    const auto shadowThread = state ? state->processThread.load(std::memory_order_relaxed) : 0;
    const auto audioThread = audioThread_.load(std::memory_order_relaxed);
    const auto mode = transport_.status_snapshot().shadow_mode;
    return mode == pulp::gpu_audio::GpuAudioShadowMode::Worker && calls > 0 &&
        shadowThread != 0 && audioThread != 0 && shadowThread != audioThread;
  }

  bool shadowInlineObserved() const noexcept {
    const auto* state = state_.get();
    const auto calls = state ? state->processCalls.load(std::memory_order_relaxed) : 0;
    const auto shadowThread = state ? state->processThread.load(std::memory_order_relaxed) : 0;
    const auto audioThread = audioThread_.load(std::memory_order_relaxed);
    const auto mode = transport_.status_snapshot().shadow_mode;
    return mode == pulp::gpu_audio::GpuAudioShadowMode::Inline && calls > 0 &&
        shadowThread != 0 && audioThread != 0 && shadowThread == audioThread;
  }

  void setShadowProcessGate(NamCpuKernelState::ProcessGate gate, void* context) noexcept {
    if (!state_) return;
    state_->processGateContext = context;
    state_->processGate.store(gate, std::memory_order_release);
  }

  std::uint64_t shadowProcessCalls() const noexcept {
    const auto* state = state_.get();
    return state ? state->processCalls.load(std::memory_order_relaxed) : 0;
  }

#if defined(T3K_GPU_NAM_TEST_SEAM)
  // Test-only seam for a caller-owned transport worker. Production creation
  // keeps the SDK-owned worker enabled. The caller must stop pumping before
  // destroying or replacing this node.
  void pumpTransport(std::uint32_t maxBlocks = 0) noexcept { transport_.pump(maxBlocks); }

  std::uintptr_t shadowProcessThreadToken() const noexcept {
    const auto* state = state_.get();
    return state ? state->processThread.load(std::memory_order_relaxed) : 0;
  }
#endif

  auto transportStatus() const noexcept { return transport_.status_snapshot(); }
  Delivery delivery() const noexcept { return transport_.delivery_snapshot(); }

private:
  GpuNam(Config config, std::unique_ptr<NamCpuKernelState> cpuState)
      : NamCpuKernelStateOwner(std::move(cpuState)),
        GpuNeuralRealtimeNode(std::move(config)) {}

  std::array<float, quantum> input_{}, wet_{};
  std::array<float, latency> dry_{};
  std::size_t position_ = 0, dryPosition_ = 0;
  std::atomic<std::uintptr_t> audioThread_{0};
  pulp::gpu_audio::GpuAudioTransport transport_;
};

} // namespace t3k
