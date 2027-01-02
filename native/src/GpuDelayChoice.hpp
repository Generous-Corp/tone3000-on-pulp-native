#pragma once

#include <cstdint>

namespace t3k {

enum class GpuDelayChoice : std::uint8_t { safer, lower };

struct GpuDelayState {
  GpuDelayChoice a1 = GpuDelayChoice::safer, a2 = GpuDelayChoice::safer;
  bool pending = false;
};

constexpr bool validGpuDelayChoice(bool a2, GpuDelayChoice choice) noexcept {
  (void)a2;
  return choice == GpuDelayChoice::safer || choice == GpuDelayChoice::lower;
}

constexpr std::uint32_t gpuLeadBlocks(bool a2, GpuDelayChoice choice) noexcept {
#if !defined(T3K_HAS_A2_PREVIEW_RECORDS) || !T3K_HAS_A2_PREVIEW_RECORDS
  (void)choice;
  return a2 ? 5u : 2u;
#else
  if (a2) return choice == GpuDelayChoice::lower ? 3u : 5u;
  return choice == GpuDelayChoice::lower ? 1u : 2u;
#endif
}

constexpr std::uint32_t gpuDelaySamples(bool a2, GpuDelayChoice choice) noexcept {
  return (gpuLeadBlocks(a2, choice) + 1u) * 128u;
}

}  // namespace t3k
