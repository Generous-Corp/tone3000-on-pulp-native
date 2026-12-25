#pragma once

#include <json.hpp>
#include <cstdint>
#include <span>
#include <string_view>

namespace t3k {

enum class GpuEligibility { Empty, NonWaveNet, A2, Eligible };

inline GpuEligibility inspectGpuEligibility(std::span<const uint8_t> bytes) {
  if (bytes.empty()) return GpuEligibility::Empty;
  try {
    const auto json = nlohmann::json::parse(bytes.begin(), bytes.end());
    if (json.value("architecture", "") != "WaveNet" ||
        !json.value("version", "").starts_with("0.5."))
      return GpuEligibility::NonWaveNet;
    const auto& config = json.at("config");
    if ((config.contains("head") && !config.at("head").is_null()) ||
        config.value("in_channels", 1) != 1 || config.value("out_channels", 1) != 1)
      return GpuEligibility::A2;
    return GpuEligibility::Eligible;
  } catch (...) {
    return GpuEligibility::NonWaveNet;
  }
}

inline std::string_view gpuEligibilityText(GpuEligibility value) {
  switch (value) {
    case GpuEligibility::Empty: return "Load an A1 WaveNet model for GPU audio";
    case GpuEligibility::NonWaveNet: return "GPU audio supports A1 WaveNet models only";
    case GpuEligibility::A2: return "A2 WaveNet models use CPU audio";
    case GpuEligibility::Eligible: return {};
  }
  return "GPU audio is unavailable";
}

}  // namespace t3k
