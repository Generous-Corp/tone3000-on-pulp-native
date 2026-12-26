#pragma once

#include <NAM/dsp.h>
#include <json.hpp>
#include <algorithm>
#include <pulp/gpu_audio/gpu_audio_transport.hpp>
#include <pulp/gpu_audio/gpu_wavenet_realtime_node.hpp>
#include "GpuEligibility.hpp"
#include <pulp/runtime/trace.hpp>
#include <pulp/runtime/trace_session.hpp>

#include <array>
#include <cstdint>
#include <span>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace t3k {

class GpuNam final : private pulp::gpu_audio::GpuWaveNetRealtimeNode {
  static constexpr uint32_t quantum = 128;
  static constexpr uint32_t lead = 2;
  static constexpr uint32_t capacity = 16;

public:
  static constexpr int blockSize = quantum;
  static constexpr int latency = (lead + 1) * quantum;
  using Delivery = pulp::gpu_audio::GpuAudioTransport::DeliverySnapshot;

  static std::unique_ptr<GpuNam> create(std::span<const uint8_t> bytes, nam::DSP& cpu,
                                        std::string_view& problem) {
    using namespace pulp::gpu_audio;
    const auto model = describeGpuModel(bytes);
    problem = gpuEligibilityText(model.eligibility);
    if (model.eligibility != GpuEligibility::Eligible) return {};
    Config setup;
    setup.session.descriptor = model.descriptor();
    setup.session.weights = model.weights;
    setup.session.slots = capacity;
    setup.session.completion_policy = GpuWaveNetCompletionPolicy::TimedWaitAny;
    setup.session.completion_wait_ns = 250'000;
    setup.completion_service_wait_ns = 250'000;
    setup.max_inflight = 4;
    setup.lead_blocks = lead;
    setup.capacity = capacity;
    setup.prewarm_blocks = (std::max(0, cpu.GetPrewarmSamples()) + quantum - 1) / quantum;
    setup.miss_policy = MissPolicy::CpuFallback;
    setup.supports_cpu_fallback = true;
    auto gpu = std::unique_ptr<GpuNam>(new GpuNam(setup, cpu));
    if (pulp::runtime::Tracing::active())
      (void)gpu->configure_trace({.enabled = true, .capture_admissions = true});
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
    if (!gpu->transport_.prepare(gpu.get(), {.ring_blocks = capacity, .run_worker_thread = true,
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

  auto transportStatus() const noexcept { return transport_.status_snapshot(); }
  Delivery delivery() const noexcept { return transport_.delivery_snapshot(); }

private:
  GpuNam(const Config& config, nam::DSP& cpu) : GpuWaveNetRealtimeNode(config), cpu_(cpu) {}

  bool cpu_fallback_prepared() const noexcept override { return true; }

  void prime_fallback(const pulp::audio::BufferView<const float>& input,
                      uint32_t frames) noexcept override {
    PULP_TRACE_SCOPE_NAMED("gpu", "tone3000_nam_prime_cpu_fallback");
    auto& slot = fallback_[fallbackPosition_];
    due_ = slot;
    std::copy_n(input.channel_ptr(0), frames, cpuInput_.data());
    NAM_SAMPLE* in[]{cpuInput_.data()};
    NAM_SAMPLE* out[]{cpuOutput_.data()};
    cpu_.process(in, out, frames);
    std::copy_n(cpuOutput_.data(), frames, slot.data());
    fallbackPosition_ = (fallbackPosition_ + 1) % lead;
  }

  void process_cpu_fallback(const pulp::audio::BufferView<const float>&,
                            pulp::audio::BufferView<float>& output,
                            uint32_t frames) noexcept override {
    std::copy_n(due_.data(), frames, output.channel_ptr(0));
  }

  nam::DSP& cpu_;
  std::array<NAM_SAMPLE, quantum> cpuInput_{}, cpuOutput_{};
  std::array<float, quantum> input_{}, wet_{}, due_{};
  std::array<std::array<float, quantum>, lead> fallback_{};
  std::array<float, latency> dry_{};
  std::size_t position_ = 0, fallbackPosition_ = 0, dryPosition_ = 0;
  pulp::gpu_audio::GpuAudioTransport transport_;
};

} // namespace t3k
