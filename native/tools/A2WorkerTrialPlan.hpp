#pragma once

#include "../src/A2CallbackTiming.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>

namespace t3k::a2::worker_trial {

inline constexpr std::size_t kWorkerTrialCellCount = 36;
inline constexpr std::uint32_t kSingleLaneSeconds = 15;
inline constexpr std::uint32_t kFourLaneSeconds = 60;
inline constexpr std::uint32_t kPrioritySeconds = 180;
inline constexpr std::uint32_t kResamplerNumerator = 160;
inline constexpr std::uint32_t kResamplerDenominator = 147;
inline constexpr std::uint32_t kResamplerInitialOffset = 35;
inline constexpr std::uint64_t kNanosecondsPerSecond = 1'000'000'000ULL;

enum class Tier : std::uint8_t { lite, full };

struct CheckedU64 {
  bool valid = false;
  std::uint64_t value = 0;

  constexpr explicit operator bool() const noexcept { return valid; }
};

constexpr CheckedU64 checkedAdd(std::uint64_t lhs, std::uint64_t rhs) noexcept {
  if (rhs > std::numeric_limits<std::uint64_t>::max() - lhs) return {};
  return {true, lhs + rhs};
}

constexpr CheckedU64 checkedMultiply(std::uint64_t lhs, std::uint64_t rhs) noexcept {
  if (lhs && rhs > std::numeric_limits<std::uint64_t>::max() / lhs) return {};
  return {true, lhs * rhs};
}

constexpr CheckedU64 checkedCeilDivide(std::uint64_t numerator,
                                       std::uint64_t denominator) noexcept {
  if (!denominator) return {};
  const auto quotient = numerator / denominator;
  const auto remainder = numerator % denominator;
  if (remainder && quotient == std::numeric_limits<std::uint64_t>::max()) return {};
  return {true, quotient + (remainder ? 1 : 0)};
}

constexpr bool supportedRate(std::uint64_t rate) noexcept {
  return rate == 44'100 || rate == 48'000 || rate == 96'000;
}

constexpr bool supportedHostFrames(std::uint64_t frames) noexcept {
  return frames == 32 || frames == 64 || frames == 128;
}

constexpr bool supportedLanes(std::uint64_t lanes) noexcept {
  return lanes == 1 || lanes == 4;
}

// The offset uses the same cumulative host-frame rounding as the diagnostic
// runner. It is a nominal elapsed-time value and does not measure a callback.
constexpr CheckedU64 nominalTimerOffsetNs(std::uint64_t cumulativeFrames,
                                          std::uint64_t rate) noexcept {
  if (!supportedRate(rate)) return {};
  const auto numerator = checkedMultiply(cumulativeFrames, kNanosecondsPerSecond);
  if (!numerator) return {};
  return {true, numerator.value / rate};
}

constexpr CheckedU64 expectedOuterCallbacks(std::uint64_t rate,
                                            std::uint64_t seconds,
                                            std::uint64_t hostFrames) noexcept {
  if (!supportedRate(rate) || !seconds || !supportedHostFrames(hostFrames)) return {};
  const auto inputFrames = checkedMultiply(rate, seconds);
  if (!inputFrames) return {};
  return checkedCeilDivide(inputFrames.value, hostFrames);
}

// This is the conversion-progress formula used by the pinned diagnostic
// source. The 44.1 kHz branch retains its per-callback rounding and initial
// phase offset. A2CallbackTiming.hpp alone does not prove a runtime resampler
// count, so callers that have observed progress should use the check below.
constexpr CheckedU64 expectedModelSamples(std::uint64_t rate,
                                          std::uint64_t hostFrames,
                                          std::uint64_t outerCallbacks) noexcept {
  if (!supportedRate(rate) || !supportedHostFrames(hostFrames) || !outerCallbacks) return {};
  const auto cumulativeFrames = checkedMultiply(hostFrames, outerCallbacks);
  if (!cumulativeFrames) return {};

  if (rate == 44'100) {
    const auto callbackNumerator = checkedMultiply(hostFrames, kResamplerNumerator);
    if (!callbackNumerator) return {};
    const auto callbackSamples = checkedCeilDivide(callbackNumerator.value,
                                                   kResamplerDenominator);
    if (!callbackSamples) return {};
    const auto callbackBound = checkedMultiply(outerCallbacks, callbackSamples.value);
    if (!callbackBound) return {};

    const auto cumulativeNumerator = checkedMultiply(cumulativeFrames.value, kResamplerNumerator);
    if (!cumulativeNumerator) return {};
    const auto phaseNumerator = checkedAdd(cumulativeNumerator.value, kResamplerInitialOffset);
    if (!phaseNumerator) return {};
    const auto phaseBound = checkedCeilDivide(phaseNumerator.value, kResamplerDenominator);
    if (!phaseBound) return {};
    return {true, std::min(callbackBound.value, phaseBound.value)};
  }

  const auto converted = checkedMultiply(cumulativeFrames.value, 48'000);
  if (!converted) return {};
  return {true, converted.value / rate};
}

constexpr CheckedU64 expectedModelQuanta(std::uint64_t rate,
                                         std::uint64_t hostFrames,
                                         std::uint64_t outerCallbacks) noexcept {
  const auto samples = expectedModelSamples(rate, hostFrames, outerCallbacks);
  if (!samples) return {};
  return {true, samples.value / model_quantum_frames};
}

// A nominal plan has no timing measurements or release authority. The
// measurement runner must bind its calibration to the actual SDK, machine
// and tier before starting a cell. A model family alone is insufficient.
struct WorkerTrialCell {
  Tier tier = Tier::lite;
  std::uint32_t sample_rate = 0;
  std::uint32_t host_frames = 0;
  std::uint32_t lanes = 0;
  std::uint32_t measurement_seconds = 0;
  bool priority = false;

  std::uint64_t outer_callbacks = 0;
  std::uint64_t cumulative_outer_frames = 0;
  std::uint64_t nominal_timer_offset_ns = 0;
  std::uint64_t expected_model_samples = 0;
  std::uint64_t expected_model_quanta_per_lane = 0;
  std::uint64_t expected_model_quanta_all_lanes = 0;
};

constexpr bool isPriorityCell(Tier tier, std::uint32_t rate, std::uint32_t frames,
                              std::uint32_t lanes) noexcept {
  return tier == Tier::lite && lanes == 4 &&
         ((rate == 44'100 && (frames == 64 || frames == 128)) ||
          (rate == 96'000 && frames == 32));
}

constexpr std::optional<WorkerTrialCell> makeWorkerTrialCell(
    Tier tier, std::uint32_t rate, std::uint32_t hostFrames, std::uint32_t lanes,
    std::uint32_t measurementSeconds, bool priority) noexcept {
  if ((tier != Tier::lite && tier != Tier::full) || !supportedRate(rate) ||
      !supportedHostFrames(hostFrames) || !supportedLanes(lanes) ||
      priority != isPriorityCell(tier, rate, hostFrames, lanes) ||
      measurementSeconds != (priority ? kPrioritySeconds
                                      : lanes == 1 ? kSingleLaneSeconds : kFourLaneSeconds))
    return std::nullopt;

  const auto callbacks = expectedOuterCallbacks(rate, measurementSeconds, hostFrames);
  if (!callbacks) return std::nullopt;
  const auto cumulativeFrames = checkedMultiply(callbacks.value, hostFrames);
  if (!cumulativeFrames) return std::nullopt;
  const auto timerOffset = nominalTimerOffsetNs(cumulativeFrames.value, rate);
  if (!timerOffset) return std::nullopt;
  const auto samples = expectedModelSamples(rate, hostFrames, callbacks.value);
  if (!samples) return std::nullopt;
  const auto quanta = expectedModelQuanta(rate, hostFrames, callbacks.value);
  if (!quanta) return std::nullopt;
  const auto allLaneQuanta = checkedMultiply(quanta.value, lanes);
  if (!allLaneQuanta) return std::nullopt;

  return WorkerTrialCell{tier,
                         rate,
                         hostFrames,
                         lanes,
                         measurementSeconds,
                         priority,
                         callbacks.value,
                         cumulativeFrames.value,
                         timerOffset.value,
                         samples.value,
                         quanta.value,
                         allLaneQuanta.value};
}

// The runner reports conversion progress per lane. This check is deliberately
// separate from plan construction because the plan has no live observation.
constexpr bool modelProgressMatchesPerLane(const WorkerTrialCell& cell,
                                           std::uint64_t observedQuanta) noexcept {
  return observedQuanta != 0 && observedQuanta == cell.expected_model_quanta_per_lane;
}

struct PlanBuild {
  std::array<WorkerTrialCell, kWorkerTrialCellCount> cells{};
  std::size_t count = 0;
  bool valid = true;

  constexpr void append(Tier tier, std::uint32_t rate, std::uint32_t frames,
                        std::uint32_t lanes, std::uint32_t seconds, bool priority) noexcept {
    if (!valid || count >= cells.size()) {
      valid = false;
      return;
    }
    const auto cell = makeWorkerTrialCell(tier, rate, frames, lanes, seconds, priority);
    if (!cell) {
      valid = false;
      return;
    }
    cells[count++] = *cell;
  }
};

constexpr PlanBuild makeWorkerTrialPlanBuild() noexcept {
  PlanBuild build{};

  // These three cells are the priority prefix from the diagnostic plan.
  build.append(Tier::lite, 44'100, 64, 4, kPrioritySeconds, true);
  build.append(Tier::lite, 44'100, 128, 4, kPrioritySeconds, true);
  build.append(Tier::lite, 96'000, 32, 4, kPrioritySeconds, true);

  constexpr std::array tiers{Tier::lite, Tier::full};
  constexpr std::array rates{44'100U, 48'000U, 96'000U};
  constexpr std::array frames{32U, 64U, 128U};
  constexpr std::array lanes{1U, 4U};
  for (const auto tier : tiers) {
    for (const auto rate : rates) {
      for (const auto hostFrames : frames) {
        for (const auto laneCount : lanes) {
          if (isPriorityCell(tier, rate, hostFrames, laneCount)) continue;
          const auto seconds = laneCount == 1 ? kSingleLaneSeconds : kFourLaneSeconds;
          build.append(tier, rate, hostFrames, laneCount, seconds, false);
        }
      }
    }
  }
  return build;
}

inline constexpr auto kWorkerTrialPlanBuild = makeWorkerTrialPlanBuild();
static_assert(kWorkerTrialPlanBuild.valid && kWorkerTrialPlanBuild.count == kWorkerTrialCellCount);
inline constexpr auto kWorkerTrialPlan = kWorkerTrialPlanBuild.cells;

template <std::size_t N>
constexpr CheckedU64 totalOuterCallbacks(const std::array<WorkerTrialCell, N>& cells) noexcept {
  std::uint64_t total = 0;
  for (const auto& cell : cells) {
    const auto next = checkedAdd(total, cell.outer_callbacks);
    if (!next) return {};
    total = next.value;
  }
  return {true, total};
}

inline constexpr auto kWorkerTrialTotalOuterCallbacks = totalOuterCallbacks(kWorkerTrialPlan);
static_assert(kWorkerTrialTotalOuterCallbacks.valid);

constexpr std::span<const WorkerTrialCell, kWorkerTrialCellCount> workerTrialPlan() noexcept {
  return kWorkerTrialPlan;
}

constexpr const WorkerTrialCell* cellAt(std::ptrdiff_t index) noexcept {
  if (index < 0 || index >= static_cast<std::ptrdiff_t>(kWorkerTrialCellCount)) return nullptr;
  return &kWorkerTrialPlan[static_cast<std::size_t>(index)];
}

} // namespace t3k::a2::worker_trial
