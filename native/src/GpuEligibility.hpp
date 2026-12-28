#pragma once

#include "A2CalibrationResources.hpp"
#include <json.hpp>
#include <pulp/gpu_audio/gpu_wavenet.hpp>
#if __has_include(<pulp/gpu_audio/gpu_model_eligibility.hpp>)
#include <pulp/gpu_audio/gpu_model_eligibility.hpp>
#endif
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace t3k {

enum class GpuEligibility { Empty, NonWaveNet, A2, UnsupportedShape, UnsupportedRate, Eligible };

struct GpuHostIdentity {
  std::string_view machineModel;
  std::string_view osBuild;
};

inline constexpr std::string_view a1GpuSafetyReason =
    "A1 uses CPU to prevent audio gaps on this Mac";

// Delivery failures moved between buffer sizes and affected single streams.
// Keep the exclusion local to the measured machine model and OS build.
inline constexpr std::string_view a1GpuRefusal(GpuHostIdentity host) noexcept {
  if (host.machineModel == "MacBookPro18,4" && host.osBuild == "26C62")
    return a1GpuSafetyReason;
  return {};
}

inline std::string_view currentA1GpuRefusal() noexcept {
#if defined(__APPLE__) && TARGET_OS_OSX
  a2_calibration_detail::HostText model{}, build{};
  return a1GpuRefusal({a2_calibration_detail::sysctlText("hw.model", model),
                       a2_calibration_detail::sysctlText("kern.osversion", build)});
#else
  return {};
#endif
}

// Load-time data only. A2 uses its own provider and has no A1 session descriptor.
struct A2Model {
  enum class Kind { Lite, Full };
  static constexpr Kind kindFromValidatedChannels(uint32_t channels) noexcept {
    return channels == 3 ? Kind::Lite : Kind::Full;
  }
  static constexpr uint32_t sampleRate = 48000, blockSize = 128, headKernel = 16;
  using Layers = std::array<uint32_t, 23>;
  static constexpr Layers kernels{6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 15, 15, 6, 6, 6, 6, 6, 6, 6};
  static constexpr Layers dilations{1, 3, 7, 17, 41, 101, 239, 1, 3, 7, 17, 41, 101, 239,
                                    1, 13, 1, 3, 7, 17, 41, 101, 239};

  Kind kind;
  std::size_t index;
  Layers layerOffsets;
  uint32_t headOffset, scaleOffset;
  std::vector<float> weights;
};

namespace gpu_model_detail {
using Json = nlohmann::json;

inline bool onlyKeys(const Json& object, std::initializer_list<std::string_view> keys) {
  if (!object.is_object()) return false;
  for (auto it = object.begin(); it != object.end(); ++it)
    if (std::find(keys.begin(), keys.end(), it.key()) == keys.end()) return false;
  return true;
}

// Compare before narrowing. JSON arithmetic conversions can truncate or wrap.
inline bool integer(const Json& value, uint32_t expected) {
  return value.is_number_integer() && value == expected;
}

inline bool optionalOne(const Json& object, const char* key) {
  return !object.contains(key) || integer(object.at(key), 1);
}

inline bool finiteFloat(const Json& value) {
  return value.is_number() && std::abs(value.get<double>()) <= std::numeric_limits<float>::max();
}

// NAM reads dimensions as int. The GPU descriptor uses uint32_t. Validate
// the common positive range before either narrowing or truncating a number.
inline bool validDimension(const Json& value) {
  return value.is_number_integer() && value > 0 && value <= std::numeric_limits<int>::max();
}

inline bool validMetadata(const Json& model) {
  if (!model.contains("metadata") || model.at("metadata").is_null()) return true;
  const auto& metadata = model.at("metadata");
  if (!metadata.is_object()) return false;
  for (const auto* key : {"loudness", "input_level_dbu", "output_level_dbu"})
    if (metadata.contains(key) && !metadata.at(key).is_null() && !finiteFloat(metadata.at(key))) return false;
  return true;
}

// NAM's is_a2_shape is built privately into Tone3000Nam. Keep its exact
// single-array topology here for the standalone eligibility target too.
inline bool validShape(const Json& config, uint32_t& channels) {
  if (!onlyKeys(config, {"layers", "head", "head_scale", "condition_dsp", "in_channels", "out_channels"}) ||
      !optionalOne(config, "in_channels") || !optionalOne(config, "out_channels") ||
      !finiteFloat(config.at("head_scale")) ||
      (config.contains("head") && !config.at("head").is_null()) ||
      (config.contains("condition_dsp") && !config.at("condition_dsp").is_null())) return false;

  const auto& layers = config.at("layers");
  if (!layers.is_array() || layers.size() != 1) return false;
  const auto& layer = layers.front();
  const auto& width = layer.at("channels");
  if (!integer(width, 3) && !integer(width, 8)) return false;
  channels = width.get<uint32_t>();
  if (!onlyKeys(layer, {"input_size", "condition_size", "channels", "bottleneck", "kernel_sizes",
                        "dilations", "activation", "gating_mode", "gated", "secondary_activation",
                        "layer1x1", "head1x1", "head", "groups_input", "groups_input_mixin", "slimmable",
                        "conv_pre_film", "conv_post_film", "input_mixin_pre_film", "input_mixin_post_film",
                        "activation_pre_film", "activation_post_film", "layer1x1_post_film", "head1x1_post_film"}) ||
      !integer(layer.at("input_size"), 1) || !integer(layer.at("condition_size"), 1) ||
      !integer(layer.at("bottleneck"), channels) || !optionalOne(layer, "groups_input") ||
      !optionalOne(layer, "groups_input_mixin") || (layer.contains("gated") && layer.at("gated") != false) ||
      (layer.contains("slimmable") && !layer.at("slimmable").is_null())) return false;

  const auto& residual = layer.at("layer1x1");
  const auto& head = layer.at("head");
  if (!onlyKeys(residual, {"active", "groups"}) || residual.at("active") != true ||
      !optionalOne(residual, "groups") || !onlyKeys(head, {"out_channels", "kernel_size", "head_dilation", "bias"}) ||
      !integer(head.at("out_channels"), 1) || !integer(head.at("kernel_size"), A2Model::headKernel) ||
      !optionalOne(head, "head_dilation") || head.at("bias") != true) return false;

  if (layer.contains("head1x1") && !layer.at("head1x1").is_null()) {
    const auto& projection = layer.at("head1x1");
    if (!onlyKeys(projection, {"active", "groups", "out_channels"}) || projection.at("active") != false ||
        !optionalOne(projection, "groups")) return false;
    if (projection.contains("out_channels")) {
      const auto& out = projection.at("out_channels");
      if (!out.is_number_integer() || out <= 0 || out > std::numeric_limits<int>::max()) return false;
    }
  }
  for (const auto& [key, value] : layer.items()) {
    if (!key.ends_with("_film")) continue;
    if (value.is_null() || value == false) continue;
    if (!onlyKeys(value, {"active", "groups", "shift"}) || value.at("active") != false ||
        !optionalOne(value, "groups") || (value.contains("shift") && !value.at("shift").is_boolean()))
      return false;
  }

  const auto& kernels = layer.at("kernel_sizes");
  const auto& dilations = layer.at("dilations");
  const auto& activations = layer.at("activation");
  const auto perLayer = [](const Json& a) { return a.is_array() && a.size() == A2Model::kernels.size(); };
  if (!perLayer(kernels) || !perLayer(dilations) || !perLayer(activations)) return false;
  for (std::size_t i = 0; i < kernels.size(); ++i) {
    const auto& a = activations[i];
    if (!integer(kernels[i], A2Model::kernels[i]) || !integer(dilations[i], A2Model::dilations[i]) ||
        !onlyKeys(a, {"type", "negative_slope"}) || a.at("type") != "LeakyReLU" ||
        !finiteFloat(a.at("negative_slope")) || std::abs(a.at("negative_slope").get<float>() - 0.01f) > 1e-7f)
      return false;
  }
  for (const auto* key : {"gating_mode", "secondary_activation"}) {
    if (!layer.contains(key) || layer.at(key).is_null()) continue;
    const auto& values = layer.at(key);
    if (!perLayer(values)) return false;
    for (const auto& v : values)
      if (std::string_view(key) == "gating_mode" ? v != "none" : !v.is_null()) return false;
  }
  return true;
}

// A standalone A2 capture is a single WaveNet with the same serialized
// topology and weight order as a tier in a SlimmableContainer.
inline GpuEligibility validateA2WaveNet(const Json& model, std::size_t index, A2Model* selected) {
  constexpr auto invalid = GpuEligibility::UnsupportedShape;
  if (model.at("architecture") != "WaveNet" || model.at("version") != "0.7.0" || !validMetadata(model))
    return invalid;
  if (model.at("sample_rate") != A2Model::sampleRate) return GpuEligibility::UnsupportedRate;
  uint32_t c = 0;
  if (!validShape(model.at("config"), c)) return invalid;

  // NAM stream: mono projection, then conv+bias, mixin and residual+bias
  // per layer, followed by the head, its bias and the authoritative scale.
  uint32_t offset = c;
  A2Model::Layers offsets{};
  for (std::size_t l = 0; l < offsets.size(); ++l) {
    offsets[l] = offset;
    offset += (A2Model::kernels[l] + 1) * c * c + 3 * c;
  }
  const auto scale = offset + A2Model::headKernel * c + 1;
  const auto& weights = model.at("weights");
  if (!weights.is_array() || weights.size() != scale + 1 ||
      !std::all_of(weights.begin(), weights.end(), finiteFloat)) return invalid;
  if (selected)
    *selected = {A2Model::kindFromValidatedChannels(c), index, offsets, offset, scale,
                 weights.get<std::vector<float>>()};
  return GpuEligibility::A2;
}

// Validate all siblings even when only the first is requested. Classification
// uses the same checks without retaining a copy of the selected weights.
inline GpuEligibility validateA2(const Json& root, double modelSize, A2Model* selected) {
  constexpr auto invalid = GpuEligibility::UnsupportedShape;
  if (!(modelSize >= 0 && modelSize <= 1)) return invalid;
  if (root.at("architecture") == "WaveNet") return validateA2WaveNet(root, 0, selected);
  if (root.at("architecture") != "SlimmableContainer" || root.at("version") != "0.7.0" ||
      !validMetadata(root) || !root.at("weights").is_array() || !root.at("weights").empty())
    return invalid;
  if (root.at("sample_rate") != A2Model::sampleRate) return GpuEligibility::UnsupportedRate;
  const auto& config = root.at("config");
  if (!onlyKeys(config, {"submodels", "in_channels", "out_channels"}) ||
      !optionalOne(config, "in_channels") || !optionalOne(config, "out_channels")) return invalid;
  const auto& entries = config.at("submodels");
  if (!entries.is_array() || entries.empty()) return invalid;

  double previous = -std::numeric_limits<double>::infinity();
  for (std::size_t i = 0; i < entries.size(); ++i) {
    const auto& entry = entries[i];
    const auto& limit = entry.at("max_value");
    if (!limit.is_number()) return invalid;
    const double threshold = limit.get<double>();
    const bool last = i + 1 == entries.size();
    if (!std::isfinite(threshold) || threshold <= previous || (last && threshold < 1))
      return invalid;
    // NAM selects the first strict upper bound, falling back to the last.
    const bool chosen = modelSize >= previous && (modelSize < threshold || last);
    previous = threshold;

    const auto result = validateA2WaveNet(entry.at("model"), i, chosen ? selected : nullptr);
    if (result != GpuEligibility::A2) return result;
  }
  return GpuEligibility::A2;
}
} // namespace gpu_model_detail

// The vendored lexer treats a raw NUL as end of input. Reject it before
// both CPU model creation and GPU inspection can accept a partial document.
inline bool containsNamNul(std::span<const uint8_t> bytes) {
  return std::find(bytes.begin(), bytes.end(), 0) != bytes.end();
}

inline std::optional<A2Model> importA2Model(std::span<const uint8_t> bytes, double modelSize) {
  if (bytes.empty() || containsNamNul(bytes)) return std::nullopt;
  try {
    A2Model selected{};
    if (gpu_model_detail::validateA2(nlohmann::json::parse(bytes.begin(), bytes.end()), modelSize, &selected) ==
        GpuEligibility::A2) return selected;
  } catch (const nlohmann::json::exception&) {
    return std::nullopt;
  }
  return std::nullopt;
}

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

// SDK 1.308.0 includes the eligibility types without the WaveNet evaluator.
// Let argument-dependent lookup test the operation on the SDK's descriptor.
inline bool acceptsGpuWaveNet(const auto& descriptor) {
  if constexpr (requires { evaluate_gpu_wavenet_eligibility(descriptor, 384, true); })
    return evaluate_gpu_wavenet_eligibility(descriptor, 384, true).accepted();
  else
    return pulp::gpu_audio::validate_gpu_wavenet_descriptor(descriptor).accepted();
}

// Parse the same shape used by provider preparation. Called on model load,
// never in the audio callback or the editor's periodic status query.
inline GpuWaveNetModel describeGpuModel(std::span<const uint8_t> bytes) {
  GpuWaveNetModel model;
  if (bytes.empty()) return model;
  if (containsNamNul(bytes)) {
    model.eligibility = GpuEligibility::UnsupportedShape;
    return model;
  }
  try {
    const auto json = nlohmann::json::parse(bytes.begin(), bytes.end());
    const auto architecture = json.value("architecture", "");
    const auto version = json.value("version", "");
    if (architecture == "SlimmableContainer" || (architecture == "WaveNet" && version == "0.7.0")) {
      model.eligibility = gpu_model_detail::validateA2(json, 0, nullptr);
      return model;
    }
    if (architecture != "WaveNet" || !version.starts_with("0.5.")) {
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
    // The A1 descriptor has no nested condition processor. Dropping it
    // would change the waveform even when the primary weights match.
    if ((config.contains("head") && !config.at("head").is_null()) ||
        (config.contains("condition_dsp") && !config.at("condition_dsp").is_null()) ||
        (config.contains("head_scale") && !gpu_model_detail::finiteFloat(config.at("head_scale"))) ||
        !gpu_model_detail::optionalOne(config, "in_channels") ||
        !gpu_model_detail::optionalOne(config, "out_channels"))
      return model;
    const auto& arrays = config.at("layers");
    if (!arrays.is_array()) return model;
    model.dilations.reserve(arrays.size());
    model.layers.reserve(arrays.size());
    for (const auto& layer : arrays) {
      if (layer.value("activation", "") != "Tanh" || layer.value("gated", false) ||
          layer.contains("bottleneck") || layer.contains("groups") ||
          layer.contains("condition_groups") || layer.contains("activation_config"))
        return model;
      for (const char* field : {"input_size", "condition_size", "channels", "kernel_size", "head_size"})
        if (!gpu_model_detail::validDimension(layer.at(field))) return model;
      const auto& dilations = layer.at("dilations");
      if (!dilations.is_array() ||
          !std::all_of(dilations.begin(), dilations.end(), gpu_model_detail::validDimension))
        return model;
      model.dilations.push_back(dilations.get<std::vector<uint32_t>>());
      model.layers.push_back({.input_size = layer.at("input_size").get<uint32_t>(),
          .condition_size = layer.at("condition_size").get<uint32_t>(),
          .channels = layer.at("channels").get<uint32_t>(),
          .kernel = layer.at("kernel_size").get<uint32_t>(),
          .head_size = layer.at("head_size").get<uint32_t>(),
          .head_bias = layer.at("head_bias").get<bool>(), .tanh_activation = true,
          .dilations = model.dilations.back()});
    }
    const auto& weights = json.at("weights");
    if (!weights.is_array() || !std::all_of(weights.begin(), weights.end(), gpu_model_detail::finiteFloat))
      return model;
    model.weights = weights.get<std::vector<float>>();
    if (acceptsGpuWaveNet(model.descriptor()))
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
    case GpuEligibility::A2: return "A2 models use CPU audio";
    case GpuEligibility::UnsupportedShape: return "This NAM architecture uses CPU audio";
    case GpuEligibility::UnsupportedRate: return "GPU models must use 48 kHz";
    case GpuEligibility::Eligible: return {};
  }
  return "GPU audio is unavailable";
}

} // namespace t3k
