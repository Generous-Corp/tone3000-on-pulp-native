#pragma once

#include "src/A2Host.hpp"
#include "src/Processor.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <ostream>
#include <span>

namespace t3k {

// The provider holds six model quanta before the first output is eligible.
// Keep this identical to validate-a2-admission.py's STAGE_DELAY.
inline constexpr std::size_t a2ReferenceChainDelay =
    (a2::providerConfig.lead + 1) * static_cast<std::size_t>(GpuNam::blockSize);
static_assert(a2ReferenceChainDelay == 768);

// Delivery may stop before any audio is dropped. Preserve the empty suffix
// for a clean render, and report both totals whenever either is nonzero.
inline void writeAggregateProtection(std::ostream& out, std::uint64_t dropouts, std::uint64_t protectedCpu) {
  if (dropouts || protectedCpu)
    out << " total_dropout_blocks=" << dropouts << " total_protected_cpu_blocks=" << protectedCpu;
}

// One record for every rig with a prepared A2 stage. On the CPU both counts are zero.
inline void writeA2Worker(std::ostream& out, std::size_t index, const Processor::GpuStatus& status) {
  if (status.a2LiteStages + status.a2FullStages)
    out << "a2_worker index=" << index << " lead_blocks=" << a2::providerConfig.lead
        << " realtime=" << status.a2RealtimeWorkers << " sdk_fallback=" << status.a2FallbackWorkers << '\n';
}

// A2 evidence is only comparable when every measured callback has the host
// block size. The renderer may still process a short tail for ordinary audio,
// but that tail cannot be admitted as a full callback measurement.
inline bool hasAlignedA2Callbacks(std::size_t totalFrames, std::size_t blockFrames,
                                  std::size_t callbackCount) noexcept {
  return totalFrames != 0 && blockFrames != 0 && totalFrames % blockFrames == 0 &&
         callbackCount == totalFrames / blockFrames;
}

// The Python evidence checker accepts a raw CPU control only at 48 kHz. All
// converted A2 controls use the matched 768-frame delay.
inline bool validA2ReferenceChainDelay(unsigned rate, std::size_t delay) noexcept {
  return delay == a2ReferenceChainDelay || (rate == 48000 && delay == 0);
}

// Four independent A2 lanes are currently prepared only by HeadlessHost.
// Hosted VST3 copies therefore cannot establish the independent-lane claim.
inline bool supportsA2LaneAdmission(bool headless, std::size_t instances,
                                    bool independentInputs) noexcept {
  return headless && (instances == 1 || (instances == 4 && independentInputs));
}

// A model's -1 sentinel resolves to its full wet default. Explicit mix values
// must remain fully wet for either A2 evidence role.
inline bool hasFullWetA2Mix(float mix) noexcept {
  return mix == -1.0f || mix == 1.0f;
}

// Walsh modulation is only part of the four-lane independent admission probe.
// Ordinary multi-instance renders retain their original constant excitation.
inline float a2LaneExcitationScale(std::size_t lane, std::size_t frame,
                                   std::size_t instances, bool a2) noexcept {
  if (lane == 0) return 1.0f;
  const float base = 1.0f - static_cast<float>(lane) / (2.0f * static_cast<float>(instances));
  if (!a2 || instances != 4) return base;
  auto bits = static_cast<unsigned>(lane & (frame & 63u));
  bool odd = false;
  while (bits) {
    odd = !odd;
    bits &= bits - 1;
  }
  const float modulation = 1.0f + (odd ? -0.125f : 0.125f);
  return base * modulation;
}

inline bool shouldBufferA2Timing(bool a2Renderer, bool measuredRealtime) noexcept {
  return a2Renderer && measuredRealtime;
}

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
inline bool canReportA2Admission(const Processor::GpuStatus& status,
                                 bool measuredRealtime) noexcept {
  return measuredRealtime && status.requested && status.available && status.problem.empty() &&
         status.a2Refusal.empty() &&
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
