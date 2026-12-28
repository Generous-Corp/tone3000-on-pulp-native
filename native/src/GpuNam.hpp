#pragma once

#include <NAM/dsp.h>
#include <NAM/get_dsp.h>
#include <json.hpp>
#include <algorithm>
#include <pulp/gpu_audio/gpu_audio_transport.hpp>
#include <pulp/gpu_audio/gpu_neural_model.hpp>
#include "GpuEligibility.hpp"
#include <pulp/runtime/crypto.hpp>
#include <pulp/runtime/trace.hpp>

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <span>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace t3k {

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
    if (state_->observer) state_->observer->startingTeardown();
  }

private:
  friend class NamStage;
  friend struct NamStageTestAccess;
  friend struct RenderShadowReport;

  bool prepareReserve(std::span<const uint8_t> bytes, std::string_view& problem) {
    // The worker owns the borrowed DSP and can be stalled inside process().
    // Never wait for it or try to take its state on the audio thread.
    reserve_ = nam::get_dsp(nlohmann::json::parse(bytes.begin(), bytes.end()));
    if (!reserve_ || reserve_->NumInputChannels() != 1 || reserve_->NumOutputChannels() != 1) {
      problem = "CPU reserve preparation failed";
      return false;
    }
    reserve_->ResetAndPrewarm(48000.0, quantum);
    problem = {};
    return true;
  }

  static std::unique_ptr<GpuNam> create(std::span<const uint8_t> bytes, nam::DSP& cpu,
                                        std::string_view& problem,
                                        ShadowPolicy shadowPolicy, bool runTransportWorker,
                                        NamShadowObserver* observer, bool preserveGpuDelay) {
    using namespace pulp::gpu_audio;
    const auto model = describeGpuModel(bytes);
    problem = gpuEligibilityText(model.eligibility);
    if (model.eligibility != GpuEligibility::Eligible) return {};

    auto cpuState = std::make_unique<NamCpuKernelState>();
    cpuState->observer = observer;
    if (preserveGpuDelay) {
      // The rig already tripped. Do not create a provider, borrow the live DSP
      // or start either worker. The same input ring primes the delayed reserve.
      auto delayed = std::unique_ptr<GpuNam>(new GpuNam(Config{}, std::move(cpuState)));
      delayed->reserveOnly_ = true;
      if (!delayed->prepareReserve(bytes, problem)) return {};
      return delayed;
    }
    cpuState->dsp = &cpu;
    cpuState->sampleRate = 48000.0;
    cpuState->maxBufferSize = static_cast<int>(quantum);
    cpuState->input.resize(quantum);
    cpuState->output.resize(quantum);
    GpuNeuralCpuKernel cpuKernel{
        .state = cpuState.get(), .prepare = prepareNamCpu,
        .process = processNamCpu, .reset = resetNamCpu};
    if (observer) {
      cpuKernel.process = [](void* raw, const float* in, float* out, uint32_t frames) noexcept {
        auto& probe = *static_cast<NamCpuKernelState*>(raw)->observer;
        if (probe.beforeProcess()) processNamCpu(raw, in, out, frames);
        else std::fill_n(out, frames, 0.0f);
        probe.afterProcess();
      };
    }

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
    setup.lead_blocks = lead;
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
    if (!gpu->prepareReserve(bytes, problem)) return {};
    if (!gpu->transport_.prepare(gpu.get(), {.ring_blocks = capacity,
                                            .run_worker_thread = runTransportWorker,
                                            .wake_on_write = true})) {
      problem = "GPU audio transport preparation failed";
      return {};
    }
    problem = {};
    return gpu;
  }

public:
  // Every input quantum replaces the oldest one in the delay line. On a
  // protected stage consume its due samples before overwriting them. Each
  // callback renders at most its own frame count on the reserve, even when
  // a quantum boundary or a dropout falls inside the callback.
  void processBlock(const NAM_SAMPLE* input, NAM_SAMPLE* output, std::size_t frames,
                    GpuRigProtection& protection) noexcept {
    for (std::size_t offset = 0; offset < frames;) {
      const auto count = std::min(quantum - position_, frames - offset);
      auto* slot = inputs_[write_].data() + position_;
      if (usingReserve()) {
        if (!renderReserve(slot, output + offset, count)) {
          std::fill_n(output + offset, count, 0.0f);
          if (!dropout_) protection.dropouts.fetch_add(1, std::memory_order_relaxed);
          dropout_ = true;
        }
      } else {
        std::copy_n(wet_.data() + position_, count, output + offset);
      }
      std::copy_n(input + offset, count, slot);
      offset += count;
      position_ += count;
      if (position_ == quantum) {
        const float* in[]{inputs_[write_].data()};
        processQuantum({in, 1, quantum}, protection, static_cast<float>(output[offset - 1]));
        position_ = 0;
      }
    }
  }

  float delayDry(float sample) noexcept {
    const auto out = std::exchange(dry_[dryPosition_], sample);
    dryPosition_ = (dryPosition_ + 1) % dry_.size();
    return out;
  }

  auto transportStatus() const noexcept {
    if (reserveOnly_) {
      pulp::gpu_audio::GpuAudioStatus cpu{};
      cpu.selected_engine = pulp::gpu_audio::GpuAudioEngine::Cpu;
      return cpu;
    }
    auto status = transport_.status_snapshot();
    const auto node = status_snapshot();
    status.shadow_late_blocks = node.shadow_late_blocks;
    status.shadow_double_miss_blocks = node.shadow_double_miss_blocks;
    status.shadow_delivered_blocks = std::min(transport_.delivery_snapshot().cpu_fallback_blocks,
                                               node.shadow_delivered_blocks);
    status.fallback_blocks = status.shadow_delivered_blocks;
    return status;
  }
  Delivery delivery() const noexcept {
    if (reserveOnly_) return {};
    // Older transports count silent double misses as fallbacks. The node
    // counts actual substitutions, the transport excludes rejected views.
    const auto delivery = transport_.delivery_snapshot();
    return {delivery.gpu_blocks,
            std::min(delivery.cpu_fallback_blocks, status_snapshot().shadow_delivered_blocks)};
  }

private:
  enum class Path { Priming, Live, Transition, Protected };
  bool usingReserve() const noexcept { return path_ == Path::Transition || path_ == Path::Protected; }

  bool missedDelivery(const auto& node) noexcept {
    const auto delivery = transport_.delivery_snapshot();
    if (delivery.invalid_blocks || delivery.silence_blocks) return true;
    if constexpr (requires { { node.shadow_double_miss_blocks() } noexcept; }) {
      return node.shadow_double_miss_blocks() != 0;
    } else {
      // SDK 1.319 records every double miss as a transport fallback. Only
      // on that path read its bounded, allocation-free node snapshot. The
      // callback writes the counter. The worker's mirror can lag indefinitely.
      if (delivery.cpu_fallback_blocks == priorFallbacks_) return false;
      priorFallbacks_ = delivery.cpu_fallback_blocks;
      return node.status_snapshot().shadow_double_miss_blocks != 0;
    }
  }

  void processQuantum(const pulp::audio::BufferView<const float>& input,
                      GpuRigProtection& protection, float lastSample) noexcept {
    write_ = (write_ + 1) % inputs_.size();
    if (usingReserve()) {
      // Count only completed, healthy reserve quanta. The first missed
      // position is a dropout even if the reserve conceals all its samples.
      if (!dropout_) protection.protectedCpuBlocks.fetch_add(1, std::memory_order_relaxed);
      dropout_ = false;
      path_ = Path::Protected;
      return;
    }
    const bool tripped = reserveOnly_ || protection.dropouts.load(std::memory_order_relaxed) != 0;
    if (!tripped) {
      float* out[]{wet_.data()};
      pulp::audio::BufferView<float> wet(out, 1, quantum);
      transport_.process(input, wet, quantum);
      if (!missedDelivery(static_cast<const GpuNeuralRealtimeNode&>(*this))) {
        if (priming_) --priming_;
        else path_ = Path::Live;
        return;
      }
      // Even a rejected startup view is a dropout. Ordinary lead padding
      // above is not. Publish the failure before checking the startup delay.
      protection.dropouts.store(1, std::memory_order_relaxed);
    }
    if (priming_) {
      --priming_;
      wet_.fill(0.0f);
      return;
    }
    dropout_ = !tripped;
    transitionStart_ = lastSample;
    path_ = path_ == Path::Live ? Path::Transition : Path::Protected;
  }

  bool renderReserve(const float* due, NAM_SAMPLE* output, std::size_t count) noexcept {
    for (std::size_t i = 0; i < count; ++i)
      reserveInput_[i] = std::isfinite(due[i]) ? due[i] : 0.0f;
    NAM_SAMPLE* source[]{reserveInput_.data()};
    NAM_SAMPLE* target[]{output};
    try {
      reserve_->process(source, target, static_cast<int>(count));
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
        const float t = static_cast<float>(position_ + i) / (quantum - 1);
        output[i] = std::lerp(start, sample, t * t * (3.0f - 2.0f * t));
      } else {
        output[i] = sample;
      }
    }
    return true;
  }

  GpuNam(Config config, std::unique_ptr<NamCpuKernelState> cpuState)
      : NamCpuKernelStateOwner(std::move(cpuState)),
        GpuNeuralRealtimeNode(std::move(config)) {}

  std::unique_ptr<nam::DSP> reserve_;
  std::array<NAM_SAMPLE, quantum> reserveInput_{};
  std::array<std::array<float, quantum>, lead + 1> inputs_{};
  std::array<float, quantum> wet_{};
  std::size_t write_ = 0, priming_ = lead;
  Path path_ = Path::Priming;
  float transitionStart_ = 0.0f;
  bool dropout_ = false;
  bool reserveOnly_ = false;
  uint64_t priorFallbacks_ = 0;
  std::array<float, latency> dry_{};
  std::size_t position_ = 0, dryPosition_ = 0;
  pulp::gpu_audio::GpuAudioTransport transport_;
};

} // namespace t3k
