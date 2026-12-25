#pragma once

#include <json.hpp>
#include <pulp/gpu_audio/gpu_wavenet.hpp>
#if __has_include(<pulp/gpu_audio/gpu_model_eligibility.hpp>)
#include <pulp/gpu_audio/gpu_model_eligibility.hpp>
#endif
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace t3k {

enum class GpuEligibility { Empty, NonWaveNet, A2, UnsupportedShape, UnsupportedRate, Eligible };

struct GpuWaveNetModel {
  GpuEligibility eligibility = GpuEligibility::Empty;
  std::vector<std::vector<uint32_t>> dilations;
  std::vector<pulp::gpu_audio::GpuWaveNetLayerDescriptor> layers;
  std::vector<float> weights;
  GpuWaveNetModel() = default;
  GpuWaveNetModel(const GpuWaveNetModel&) = delete;
  GpuWaveNetModel& operator=(const GpuWaveNetModel&) = delete;
  GpuWaveNetModel(GpuWaveNetModel&&) = default;
  GpuWaveNetModel& operator=(GpuWaveNetModel&&) = default;

  pulp::gpu_audio::GpuWaveNetDescriptor descriptor() const {
    return {.block_size = 128, .sample_rate = 48000, .stream_instances = 1,
            .head_scale = weights.empty() ? 0.0f : weights.back(),
            .layers = layers, .weight_count = weights.size()};
  }
};

// Parse the same shape used by provider preparation. Called on model load,
// never in the audio callback or the editor's periodic status query.
inline GpuWaveNetModel describeGpuModel(std::span<const uint8_t> bytes) {
  GpuWaveNetModel model;
  if (bytes.empty()) return model;
  try {
    const auto json = nlohmann::json::parse(bytes.begin(), bytes.end());
    const auto architecture = json.value("architecture", "");
    if (architecture == "SlimmableContainer") {
      model.eligibility = GpuEligibility::A2;
      return model;
    }
    if (architecture != "WaveNet" || !json.value("version", "").starts_with("0.5.")) {
      model.eligibility = GpuEligibility::NonWaveNet;
      return model;
    }
    const auto rate = json.value("sample_rate", 48000.0);
    if (rate != 48000.0) {
      model.eligibility = GpuEligibility::UnsupportedRate;
      return model;
    }
    model.eligibility = GpuEligibility::UnsupportedShape;
    const auto& config = json.at("config");
    if ((config.contains("head") && !config.at("head").is_null()) ||
        config.value("in_channels", 1) != 1 || config.value("out_channels", 1) != 1)
      return model;
    const auto& arrays = config.at("layers");
    model.dilations.reserve(arrays.size());
    model.layers.reserve(arrays.size());
    for (const auto& layer : arrays) {
      if (layer.value("activation", "") != "Tanh" || layer.value("gated", false) ||
          layer.contains("bottleneck") || layer.contains("groups") ||
          layer.contains("condition_groups") || layer.contains("activation_config"))
        return model;
      model.dilations.push_back(layer.at("dilations").get<std::vector<uint32_t>>());
      model.layers.push_back({.input_size = layer.at("input_size").get<uint32_t>(),
          .condition_size = layer.at("condition_size").get<uint32_t>(),
          .channels = layer.at("channels").get<uint32_t>(),
          .kernel = layer.at("kernel_size").get<uint32_t>(),
          .head_size = layer.at("head_size").get<uint32_t>(),
          .head_bias = layer.at("head_bias").get<bool>(), .tanh_activation = true,
          .dilations = model.dilations.back()});
    }
    model.weights = json.at("weights").get<std::vector<float>>();
    if (!std::all_of(model.weights.begin(), model.weights.end(), [](float w) { return std::isfinite(w); }))
      return model;
#if __has_include(<pulp/gpu_audio/gpu_model_eligibility.hpp>)
    if (pulp::gpu_audio::evaluate_gpu_wavenet_eligibility(model.descriptor(), 384, true).accepted())
#else
    // Older released SDKs expose the same descriptor validator.
    if (pulp::gpu_audio::validate_gpu_wavenet_descriptor(model.descriptor()).accepted())
#endif
      model.eligibility = GpuEligibility::Eligible;
  } catch (const nlohmann::json::exception&) {
    model.eligibility = GpuEligibility::UnsupportedShape;
  }
  return model;
}

inline GpuEligibility inspectGpuEligibility(std::span<const uint8_t> bytes) {
  return describeGpuModel(bytes).eligibility;
}

inline std::string_view gpuEligibilityText(GpuEligibility value) {
  switch (value) {
    case GpuEligibility::Empty: return "Load an A1 WaveNet model for GPU audio";
    case GpuEligibility::NonWaveNet: return "GPU audio supports compatible A1 WaveNet models";
    case GpuEligibility::A2: return "A2 and other slimmable models use CPU audio";
    case GpuEligibility::UnsupportedShape: return "This NAM architecture uses CPU audio";
    case GpuEligibility::UnsupportedRate: return "GPU models must use 48 kHz";
    case GpuEligibility::Eligible: return {};
  }
  return "GPU audio is unavailable";
}

} // namespace t3k
