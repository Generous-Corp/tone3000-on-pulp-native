#pragma once

#include "src/A2Host.hpp"
#include "src/Processor.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <span>

namespace t3k {

// Only four-instance A2 lane captures need this admission check, including
// their CPU references. Other renders keep their existing excitation.
inline bool validLaneExcitation(bool isA2, std::size_t instances, std::span<const float> left,
                                std::span<const float> right) noexcept {
  if (!isA2 || instances != 4) return true;
  if (left.size() != right.size()) return false;

  // Subtracting each extra lane's base gain times lane zero leaves three
  // Walsh codes. Together with lane zero they span four directions only
  // when every frame phase survives the processor's stereo fold-down.
  std::array<double, 4> phasePeaks{};
  double peak = 1.0;
  for (std::size_t frame = 0; frame < left.size(); ++frame) {
    const double l = left[frame], r = right[frame];
    if (!std::isfinite(l) || !std::isfinite(r)) return false;
    peak = std::max({peak, std::abs(l), std::abs(r)});
    auto& phase = phasePeaks[frame % 4];
    phase = std::max(phase, std::abs((l + r) * 0.5));
  }
  // Match require_full_rank_excitation in validate-a2-admission.py. Even
  // lane 3's modulation must clear -95 dB relative to full scale or peak.
  constexpr double weakestModulation = 0.625 / 8.0;
  const double floor = std::pow(10.0, -95.0 / 20.0) * peak;
  return *std::min_element(phasePeaks.begin(), phasePeaks.end()) * weakestModulation > floor;
}

// One evidence row describes one active model in one independent instance.
// A preference, an accepted setup or historical GPU counts alone are insufficient.
inline bool canReportA2Admission(const Processor::GpuStatus& status) noexcept {
  return status.requested && status.available && status.problem.empty() && status.a2Refusal.empty() &&
         status.a2LiteStages + status.a2FullStages == 1 && status.activeA2GpuStages == 1 &&
         status.gpuStages == 1 && status.activeGpuStages == 1 && !status.cpuStages &&
         !status.primingStages && !status.fallbackStages && !status.mixedDeliveryHistory &&
         status.gpuBlocks && status.completedBlocks >= status.gpuBlocks &&
         status.completedBlocks - status.gpuBlocks <= a2::providerConfig.lead && !status.fallbackBlocks &&
         !status.dropoutBlocks && !status.protectedCpuBlocks &&
         status.recovery == pulp::gpu_audio::GpuAudioRecoveryReason::None;
}

// A CPU reference must be an intentional CPU selection, never a refused
// request or a lane that fell back during rendering.
inline bool canReportA2Control(const Processor::GpuStatus& status) noexcept {
  return !status.requested && status.available && status.problem.empty() && status.a2Refusal.empty() &&
         status.a2LiteStages + status.a2FullStages == 1 && status.cpuStages == 1 &&
         !status.gpuStages && !status.activeA2GpuStages && !status.activeGpuStages &&
         !status.primingStages && !status.fallbackStages && !status.mixedDeliveryHistory &&
         !status.gpuBlocks && !status.completedBlocks && !status.fallbackBlocks &&
         !status.dropoutBlocks && !status.protectedCpuBlocks &&
         status.recovery == pulp::gpu_audio::GpuAudioRecoveryReason::None;
}

} // namespace t3k
