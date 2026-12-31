#include "A2WorkerTrialPlan.hpp"

#include <array>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace t3k::a2::worker_trial;

void require(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

std::size_t rateIndex(std::uint32_t rate) {
  return rate == 44'100 ? 0 : rate == 48'000 ? 1 : 2;
}

std::size_t frameIndex(std::uint32_t frames) {
  return frames == 32 ? 0 : frames == 64 ? 1 : 2;
}

std::size_t tierIndex(Tier tier) { return tier == Tier::lite ? 0 : 1; }

std::size_t laneIndex(std::uint32_t lanes) { return lanes == 1 ? 0 : 1; }

std::size_t shapeIndex(const WorkerTrialCell& cell) {
  return (((tierIndex(cell.tier) * 3) + rateIndex(cell.sample_rate)) * 3 +
          frameIndex(cell.host_frames)) *
             2 +
         laneIndex(cell.lanes);
}

std::uint64_t referenceCeilDivide(std::uint64_t numerator, std::uint64_t denominator) {
  return numerator / denominator + (numerator % denominator != 0 ? 1 : 0);
}

std::uint64_t referenceOuterCallbacks(const WorkerTrialCell& cell) {
  return referenceCeilDivide(static_cast<std::uint64_t>(cell.sample_rate) *
                                 cell.measurement_seconds,
                             cell.host_frames);
}

std::uint64_t referenceModelSamples(const WorkerTrialCell& cell,
                                    std::uint64_t outerCallbacks) {
  const auto totalFrames = outerCallbacks * cell.host_frames;
  if (cell.sample_rate == 44'100) {
    const auto perCallback = referenceCeilDivide(static_cast<std::uint64_t>(cell.host_frames) * 160,
                                                 147);
    const auto callbackBound = outerCallbacks * perCallback;
    const auto phaseBound = referenceCeilDivide(totalFrames * 160 + 35, 147);
    return callbackBound < phaseBound ? callbackBound : phaseBound;
  }
  return totalFrames * 48'000 / cell.sample_rate;
}

void checkAllCells() {
  const auto cells = workerTrialPlan();
  require(cells.size() == kWorkerTrialCellCount, "plan does not contain 36 cells");

  for (const auto& cell : cells) {
    const auto callbacks = referenceOuterCallbacks(cell);
    const auto cumulativeFrames = callbacks * cell.host_frames;
    const auto timerOffset = cumulativeFrames * kNanosecondsPerSecond / cell.sample_rate;
    const auto samples = referenceModelSamples(cell, callbacks);
    const auto quanta = samples / t3k::a2::model_quantum_frames;
    const auto allLaneQuanta = quanta * cell.lanes;

    require(callbacks == cell.outer_callbacks,
            "outer callback count changed");
    require(cumulativeFrames == cell.cumulative_outer_frames,
            "cumulative outer frames changed");
    require(timerOffset == cell.nominal_timer_offset_ns,
            "nominal timer offset changed");
    require(samples == cell.expected_model_samples,
            "model sample count changed");
    require(quanta == cell.expected_model_quanta_per_lane,
            "per-lane model quantum count changed");
    require(allLaneQuanta == cell.expected_model_quanta_all_lanes,
            "all-lane model quantum count changed");
    require(cell.priority == isPriorityCell(cell.tier, cell.sample_rate, cell.host_frames,
                                            cell.lanes),
            "priority flag changed");
    const auto expectedSeconds = cell.priority ? kPrioritySeconds
                                               : cell.lanes == 1 ? kSingleLaneSeconds
                                                                 : kFourLaneSeconds;
    require(cell.measurement_seconds == expectedSeconds, "measurement duration changed");
    require(cell.outer_callbacks && cell.expected_model_quanta_per_lane,
            "cell has no scheduled work");
  }
}

void checkShapeCompleteness() {
  // Natural tier/rate/block/lane indexes. The first three priority cells
  // are moved to the front, all 33 remaining indexes stay in order.
  constexpr std::array<std::size_t, 36> orderByShape{
      3, 5, 13, 0, 1, 2, 4, 6, 7, 8, 9, 10, 11, 12, 14, 15, 16, 17,
      18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35};
  std::array<bool, 36> seen{};
  std::size_t priorityCount = 0;

  for (std::size_t order = 0; order < workerTrialPlan().size(); ++order) {
    const auto& cell = workerTrialPlan()[order];
    const auto index = shapeIndex(cell);
    require(index < seen.size() && !seen[index], "duplicate or invalid shape");
    require(index == orderByShape[order], "cell order differs from the measurement runner");
    seen[index] = true;
    if (cell.priority) ++priorityCount;
  }

  for (const auto present : seen) require(present, "missing shape or lane count");
  require(priorityCount == 3, "priority prefix has the wrong size");

  constexpr std::array expectedPrefix{
      WorkerTrialCell{Tier::lite, 44'100, 64, 4, kPrioritySeconds, true},
      WorkerTrialCell{Tier::lite, 44'100, 128, 4, kPrioritySeconds, true},
      WorkerTrialCell{Tier::lite, 96'000, 32, 4, kPrioritySeconds, true},
  };
  for (std::size_t i = 0; i < expectedPrefix.size(); ++i) {
    const auto& actual = workerTrialPlan()[i];
    const auto& expected = expectedPrefix[i];
    require(actual.tier == expected.tier && actual.sample_rate == expected.sample_rate &&
                actual.host_frames == expected.host_frames && actual.lanes == expected.lanes &&
                actual.measurement_seconds == expected.measurement_seconds && actual.priority,
            "priority cell order changed");
  }
}

void checkCumulativeRoundingAndResamplerPhase() {
  // The initial phase contributes one extra sample at this boundary.
  // Removing it yields 209. The full-length cells alone cannot prove this.
  const auto sixth = expectedModelSamples(44'100, 32, 6);
  require(sixth.valid && sixth.value == 210, "44.1 kHz initial phase was lost");
  const auto cell = makeWorkerTrialCell(Tier::lite, 44'100, 32, 1, 15, false);
  require(cell.has_value(), "rounded 44.1 kHz cell was rejected");
  require(cell->outer_callbacks == 20'672, "44.1 kHz callback ceiling changed");
  require(cell->cumulative_outer_frames == 661'504, "cumulative frame rounding changed");
  require(cell->nominal_timer_offset_ns == 15'000'090'702ULL,
          "nominal timer offset does not use cumulative frames");
  require(cell->expected_model_samples == 720'005,
          "44.1 kHz initial resampler phase was omitted");
  require(cell->expected_model_quanta_per_lane == 5'625,
          "44.1 kHz model quantum floor changed");
  require(modelProgressMatchesPerLane(*cell, 5'625), "matching conversion progress was rejected");
  require(!modelProgressMatchesPerLane(*cell, 5'626), "mismatched conversion progress was accepted");

  const auto priority = makeWorkerTrialCell(Tier::lite, 44'100, 128, 4, kPrioritySeconds, true);
  require(priority.has_value(), "priority cell was rejected");
  require(priority->outer_callbacks == 62'016 && priority->cumulative_outer_frames == 7'938'048,
          "priority cumulative frame count changed");
  require(priority->expected_model_samples == 8'640'053 &&
              priority->expected_model_quanta_per_lane == 67'500 &&
              priority->expected_model_quanta_all_lanes == 270'000,
          "priority resampler phase or lane total changed");

  const auto exact = makeWorkerTrialCell(Tier::full, 48'000, 32, 1, 15, false);
  require(exact.has_value() && exact->outer_callbacks == 22'500 &&
              exact->cumulative_outer_frames == 720'000 &&
              exact->nominal_timer_offset_ns == 15'000'000'000ULL,
          "exact-rate cumulative rounding changed");
}

void checkInvalidIndexesAndEdgeCases() {
  require(!makeWorkerTrialCell(static_cast<Tier>(2), 48'000, 32, 1, 15, false),
          "invalid model tier was accepted");
  require(!makeWorkerTrialCell(Tier::lite, 44'100, 64, 4, 60, false),
          "a priority cell was demoted");
  require(!makeWorkerTrialCell(Tier::full, 44'100, 64, 4, 180, true),
          "a regular cell was promoted");
  require(!makeWorkerTrialCell(Tier::lite, 96'000, 32, 4, 60, true),
          "a priority cell was shortened");
  require(!makeWorkerTrialCell(Tier::full, 48'000, 32, 4, 15, false),
          "a four-lane cell used a single-lane duration");
  require(!makeWorkerTrialCell(Tier::full, 48'000, 32, 1, 60, false),
          "a single-lane cell used a four-lane duration");
  require(!modelProgressMatchesPerLane({}, 0), "empty trial was counted as progress");
  require(cellAt(-1) == nullptr, "negative cell index was accepted");
  require(cellAt(static_cast<std::ptrdiff_t>(kWorkerTrialCellCount)) == nullptr,
          "one-past-end cell index was accepted");
  require(cellAt(0) != nullptr && cellAt(35) != nullptr, "valid cell index was rejected");

  constexpr auto max = std::numeric_limits<std::uint64_t>::max();
  require(!checkedAdd(max, 1).valid, "addition overflow was accepted");
  require(!checkedMultiply(max, 2).valid, "multiplication overflow was accepted");
  require(!checkedCeilDivide(1, 0).valid, "zero divisor was accepted");
  require(checkedCeilDivide(0, 7).valid && checkedCeilDivide(0, 7).value == 0,
          "zero numerator changed");
  require(!nominalTimerOffsetNs(max, 44'100).valid, "timer offset overflow was accepted");
  require(!expectedOuterCallbacks(44'100, max, 32).valid,
          "callback count overflow was accepted");
  require(!expectedModelSamples(44'100, 128, 0).valid,
          "zero callback conversion was accepted");

  require(!makeWorkerTrialCell(Tier::lite, 44'101, 32, 1, 15, false).has_value(),
          "invalid rate was accepted");
  require(!makeWorkerTrialCell(Tier::lite, 44'100, 16, 1, 15, false).has_value(),
          "invalid host buffer was accepted");
  require(!makeWorkerTrialCell(Tier::lite, 44'100, 32, 2, 15, false).has_value(),
          "invalid lane count was accepted");
  require(!makeWorkerTrialCell(Tier::lite, 44'100, 32, 1, 0, false).has_value(),
          "zero measurement duration was accepted");
}

void checkPlanTotal() {
  const auto total = totalOuterCallbacks(kWorkerTrialPlan);
  require(total.valid && total.value == kWorkerTrialTotalOuterCallbacks.value,
          "plan total callback count changed");
  require(total.value == 2'027'042, "plan total callback count changed from reference");
}
} // namespace

int main() try {
  checkAllCells();
  checkShapeCompleteness();
  checkCumulativeRoundingAndResamplerPhase();
  checkInvalidIndexesAndEdgeCases();
  checkPlanTotal();
  std::cout << "A2 worker trial plan checked 36 cells, priority order, rounding, phase, and bounds\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
