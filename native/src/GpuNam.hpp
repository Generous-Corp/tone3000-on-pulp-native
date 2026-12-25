#pragma once

#include <NAM/dsp.h>
#include <json.hpp>
#include <algorithm>
#include <pulp/gpu_audio/gpu_audio_transport.hpp>
#include <pulp/gpu_audio/gpu_model_eligibility.hpp>
#include <pulp/gpu_audio/gpu_wavenet_realtime_node.hpp>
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
    problem = "GPU needs a compatible NAM A1 WaveNet model";
    const auto json = nlohmann::json::parse(bytes.begin(), bytes.end());
    if (json.value("architecture", "") != "WaveNet" ||
        !json.value("version", "").starts_with("0.5.")) return {};
    const auto& config = json.at("config");
    if ((config.contains("head") && !config.at("head").is_null()) ||
        config.value("in_channels", 1) != 1 || config.value("out_channels", 1) != 1)
      return {};

    const auto& arrays = config.at("layers");
    std::vector<std::vector<uint32_t>> dilations;
    std::vector<GpuWaveNetLayerDescriptor> layers;
    dilations.reserve(arrays.size());
    layers.reserve(arrays.size());
    for (const auto& layer : arrays) {
      if (layer.value("activation", "") != "Tanh" || layer.value("gated", false) ||
          layer.contains("bottleneck") || layer.contains("groups") ||
          layer.contains("condition_groups") || layer.contains("activation_config"))
        return {};
      dilations.push_back(layer.at("dilations").get<std::vector<uint32_t>>());
      layers.push_back({
          .input_size = layer.at("input_size").get<uint32_t>(),
          .condition_size = layer.at("condition_size").get<uint32_t>(),
          .channels = layer.at("channels").get<uint32_t>(),
          .kernel = layer.at("kernel_size").get<uint32_t>(),
          .head_size = layer.at("head_size").get<uint32_t>(),
          .head_bias = layer.at("head_bias").get<bool>(),
          .tanh_activation = true,
          .dilations = dilations.back(),
      });
    }
    const auto weights = json.at("weights").get<std::vector<float>>();
    if (weights.empty()) return {};
    Config setup;
    setup.session.descriptor = {
        .block_size = quantum, .sample_rate = 48000, .stream_instances = 1,
        .head_scale = weights.back(), .layers = layers, .weight_count = weights.size(),
    };
    const auto eligibility = evaluate_gpu_wavenet_eligibility(
        setup.session.descriptor, latency, true);
    if (!eligibility.accepted()) {
      problem = gpu_model_eligibility_reason_name(eligibility.reason);
      return {};
    }
    if (!validate_gpu_wavenet_descriptor(setup.session.descriptor).accepted()) return {};
    setup.session.weights = weights;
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
