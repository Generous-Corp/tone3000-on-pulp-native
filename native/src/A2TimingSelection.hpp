#pragma once

#include "A2CallbackTiming.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace t3k::a2 {

inline constexpr std::size_t a2TimingShapeCellCount = 9;
inline constexpr std::size_t a2TimingApprovalCellCount = 12;
inline constexpr std::uint32_t a2TimingLaneSingle = 1;
inline constexpr std::uint32_t a2TimingLaneCapacity = 4;

// These are qualification thresholds from the Pulp A2 record contract. They
// describe evidence completeness, not a measured runtime value.
inline constexpr std::uint64_t a2TimingMinimumPacedCallbacks = 10'000;
inline constexpr std::uint64_t a2TimingMinimumPacedQuantaPerLane = 112'500;

constexpr std::uint64_t a2TimingFnvByte(std::uint64_t value, std::uint8_t byte) noexcept {
  return (value ^ byte) * 1'099'511'628'211ULL;
}

constexpr std::uint64_t a2TimingFnvU32(std::uint64_t value, std::uint32_t field) noexcept {
  for (unsigned shift = 0; shift < 32; shift += 8)
    value = a2TimingFnvByte(value, static_cast<std::uint8_t>(field >> shift));
  return value;
}

constexpr std::uint64_t a2TimingFnvU64(std::uint64_t value, std::uint64_t field) noexcept {
  for (unsigned shift = 0; shift < 64; shift += 8)
    value = a2TimingFnvByte(value, static_cast<std::uint8_t>(field >> shift));
  return value;
}

// One row per producer record cell. Paced quanta count all instances together.
struct MeasuredTimingCell {
  std::uint32_t sample_rate = 0;
  std::uint32_t block_frames = 0;
  std::uint32_t instances = 0;
  std::uint64_t worst_delivery_us = 0;
  std::uint64_t paced_callbacks = 0;
  std::uint64_t paced_quanta = 0;
  bool passed = false;
};

// Separate short worker handoff runs, one and four streams at the same shape.
// They provide neither calibration samples nor GPU delivery times.
struct MeasuredLaneTiming {
  std::uint64_t submission_allowance_ns = 0;
  std::uint64_t shortest_outer_gap_ns = 0;
};

struct MeasuredTimingPair {
  std::uint32_t sample_rate = 0;
  std::uint32_t block_frames = 0;
  MeasuredLaneTiming single{};
  MeasuredLaneTiming four{};
  // Nonzero only when the reviewed worker run excluded this entire shape.
  // Never fill in measurements for an unavailable pair.
  std::array<std::uint8_t, 32> workerUnavailableSha256{};
};

struct MeasuredTimingApproval {
  std::string_view recordId{};
  std::string_view sha256{};
  std::string_view tierId{}; // "lite" or "full", shared by every model of that kind
  std::array<MeasuredTimingCell, a2TimingApprovalCellCount> cells{};
  std::array<MeasuredTimingPair, a2TimingShapeCellCount> timings{};
};

constexpr std::uint64_t a2TimingTableChecksum(
    std::span<const MeasuredTimingApproval> approvals) noexcept {
  auto value = 14'695'981'039'346'656'037ULL;
  const auto appendText = [&value](std::string_view text) constexpr {
    for (const auto character : text)
      value = a2TimingFnvByte(value, static_cast<std::uint8_t>(character));
  };
  for (const auto& approval : approvals) {
    appendText(approval.recordId);
    appendText(approval.sha256);
    appendText(approval.tierId);
    for (const auto& cell : approval.cells) {
      value = a2TimingFnvU32(value, cell.sample_rate);
      value = a2TimingFnvU32(value, cell.block_frames);
      value = a2TimingFnvU32(value, cell.instances);
      value = a2TimingFnvU64(value, cell.worst_delivery_us);
      value = a2TimingFnvU64(value, cell.paced_callbacks);
      value = a2TimingFnvU64(value, cell.paced_quanta);
      value = a2TimingFnvByte(value, cell.passed ? 1 : 0);
    }
    for (const auto& timing : approval.timings) {
      value = a2TimingFnvU32(value, timing.sample_rate);
      value = a2TimingFnvU32(value, timing.block_frames);
      value = a2TimingFnvU64(value, timing.single.submission_allowance_ns);
      value = a2TimingFnvU64(value, timing.single.shortest_outer_gap_ns);
      value = a2TimingFnvU64(value, timing.four.submission_allowance_ns);
      value = a2TimingFnvU64(value, timing.four.shortest_outer_gap_ns);
      for (auto byte : timing.workerUnavailableSha256)
        value = a2TimingFnvByte(value, byte);
    }
  }
  return value;
}

enum class TimingSelectionReason : std::uint8_t {
  selected,
  missing_approval,
  identity_mismatch,
  unsupported_profile,
  incomplete_approval,
  inconsistent_approval,
  deadline_too_tight,
  failed_cell,
  worker_deadline_missed,
  unstable_full_tier,
  unstable_lite_tier,
};

struct SelectedMeasuredTiming {
  bool valid = false;
  TimingSelectionReason reason = TimingSelectionReason::missing_approval;
  PreparedCallbackTiming timing{};
  std::uint64_t worst_delivery_us = 0;
  std::uint64_t submission_allowance_ns = 0;
  std::uint64_t shortest_outer_gap_ns = 0;

  constexpr explicit operator bool() const noexcept { return valid; }
};

constexpr std::string_view timingSelectionReasonName(TimingSelectionReason reason) noexcept {
  switch (reason) {
    case TimingSelectionReason::selected: return "none";
    case TimingSelectionReason::missing_approval: return "no_timing_approval";
    case TimingSelectionReason::identity_mismatch: return "timing_approval_mismatch";
    case TimingSelectionReason::unsupported_profile: return "timing_profile_unsupported";
    case TimingSelectionReason::incomplete_approval: return "timing_approval_incomplete";
    case TimingSelectionReason::inconsistent_approval: return "timing_approval_inconsistent";
    case TimingSelectionReason::deadline_too_tight: return "deadline_too_tight";
    case TimingSelectionReason::failed_cell: return "failed_cell";
    case TimingSelectionReason::worker_deadline_missed: return "worker_deadline_missed";
    case TimingSelectionReason::unstable_lite_tier: return "unstable_lite_tier";
    case TimingSelectionReason::unstable_full_tier: return "unstable_full_tier";
  }
  return "timing_approval_inconsistent";
}

constexpr bool a2TimingRate(double rate) noexcept {
  return rate == 44'100 || rate == 48'000 || rate == 96'000;
}

constexpr bool a2TimingBlock(std::uint32_t frames) noexcept {
  return frames == 32 || frames == 64 || frames == 128;
}

constexpr std::size_t a2TimingRateIndex(std::uint32_t rate) noexcept {
  return rate == 44'100 ? 0 : rate == 48'000 ? 1 : 2;
}

constexpr std::size_t a2TimingBlockIndex(std::uint32_t frames) noexcept {
  return frames == 32 ? 0 : frames == 64 ? 1 : 2;
}

constexpr std::size_t a2TimingShapeIndex(std::uint32_t rate, std::uint32_t frames) noexcept {
  return a2TimingRateIndex(rate) * 3 + a2TimingBlockIndex(frames);
}

// Call only after validating the rate, block and nonzero lane count.
// All lanes share the same converter phase and submission callbacks.
constexpr bool a2TimingPassingCountsMatch(const MeasuredTimingCell& cell) noexcept {
  if (!cell.instances || cell.paced_quanta % cell.instances) return false;
  const auto measured = cell.paced_quanta / cell.instances;
  if (measured < a2TimingMinimumPacedQuantaPerLane) return false;
  if (cell.sample_rate != 44'100 || cell.block_frames != 128)
    return cell.paced_callbacks == measured;

  // 147 host callbacks carry 160 model quanta. Split off whole periods
  // before adding warmup to avoid overflow for any 64-bit delivery total.
  constexpr std::uint64_t warmup = 375;
  constexpr auto first = ((warmup + 1) * 147 - 1) / 160;
  const auto last = (measured / 160) * 147 + ((warmup + measured % 160) * 147 - 1) / 160;
  return cell.paced_callbacks == last - first + 1;
}

// Pulp counts callbacks across the whole lane group, but deliveries per
// stream. A refused callback is not counted. Only the last three submissions
// per stream can still be outstanding when the producer stops.
constexpr bool a2TimingFailedObservationRepresentable(const MeasuredTimingCell& cell) noexcept {
  constexpr std::uint64_t budget = a2TimingMinimumPacedQuantaPerLane;
  constexpr std::uint64_t warmup = 375;
  constexpr std::uint64_t slots = 3;
  const auto callbacks = cell.paced_callbacks;
  const auto deliveries = cell.paced_quanta;
  if ((deliveries == 0) != (cell.worst_delivery_us == 0) || callbacks > budget)
    return false;

  // Only 44.1 kHz at 128 frames can submit two model quanta in a callback.
  // Count the actual converter phase, including the final partial quantum.
  const auto brought = static_cast<std::uint64_t>(cell.block_frames) * 48'000;
  const auto needed = static_cast<std::uint64_t>(cell.sample_rate) * model_quantum_frames;
  const auto perLane = [&](std::uint64_t count) constexpr {
    if (!count || brought <= needed) return std::min(budget, count);
    const auto first = ((warmup + 1) * needed - 1) / brought;
    return std::min(budget, (first + count) * brought / needed - warmup);
  };
  if (callbacks && perLane(callbacks - 1) == budget) return false;
  const auto submitted = perLane(callbacks) * cell.instances;
  const auto next = perLane(callbacks + 1) * cell.instances;
  // An uncounted terminal callback must have at least one refusal.
  const auto maximum = next > submitted ? next - 1 : submitted;
  return deliveries <= maximum && deliveries + slots * cell.instances >= submitted;
}

constexpr bool completeLane(const MeasuredLaneTiming& lane) noexcept {
  return lane.submission_allowance_ns && lane.shortest_outer_gap_ns;
}

// Both tiers missed delivery deadlines at different settings across quiet
// runs. Replacing an approval digest cannot qualify this hardware and OS.
constexpr TimingSelectionReason priorFailure(std::string_view recordId) noexcept {
  if (recordId == "MacBookPro18,4-26C62-full.json") return TimingSelectionReason::unstable_full_tier;
  if (recordId == "MacBookPro18,4-26C62-lite.json") return TimingSelectionReason::unstable_lite_tier;
  return TimingSelectionReason::selected;
}

constexpr SelectedMeasuredTiming selectMeasuredTiming(
    const MeasuredTimingApproval* approval, std::string_view recordId, std::string_view sha256,
    std::string_view tierId, double rate, std::uint32_t frames, std::uint32_t lead = a2LeadBlocks) noexcept {
  if (const auto held = priorFailure(recordId); held != TimingSelectionReason::selected)
    return {.reason = held};
  if (!approval) return {};
  if (recordId.empty() || sha256.empty() || (tierId != "lite" && tierId != "full") ||
      approval->recordId != recordId || approval->sha256 != sha256 || approval->tierId != tierId)
    return {.reason = TimingSelectionReason::identity_mismatch};

  if (!a2TimingRate(rate) || !a2TimingBlock(frames) || lead != a2LeadBlocks)
    return {.reason = TimingSelectionReason::unsupported_profile};
  const auto hostRate = static_cast<std::uint32_t>(rate);

  // Nine exact four-stream keys followed by three single-stream rate keys.
  // Index by key because the producer interleaves the two sets in its record.
  std::array<std::uint64_t, a2TimingApprovalCellCount> delivery{};
  std::array<bool, a2TimingApprovalCellCount> seen{};
  std::array<bool, a2TimingApprovalCellCount> failed{};
  for (const auto& cell : approval->cells) {
    if (!a2TimingRate(cell.sample_rate) || !a2TimingBlock(cell.block_frames))
      return {.reason = TimingSelectionReason::unsupported_profile};
    const bool single = cell.instances == a2TimingLaneSingle;
    if ((single && cell.block_frames != 128) || (!single && cell.instances != a2TimingLaneCapacity))
      return {.reason = TimingSelectionReason::inconsistent_approval};
    const auto index = single ? a2TimingShapeCellCount + a2TimingRateIndex(cell.sample_rate)
                              : a2TimingShapeIndex(cell.sample_rate, cell.block_frames);
    if (seen[index])
      return {.reason = TimingSelectionReason::incomplete_approval};
    seen[index] = true;
    failed[index] = !cell.passed;
    if (!cell.passed && !a2TimingFailedObservationRepresentable(cell))
      return {.reason = TimingSelectionReason::inconsistent_approval};
    if (cell.passed &&
        (!cell.worst_delivery_us || cell.paced_callbacks < a2TimingMinimumPacedCallbacks ||
         !a2TimingPassingCountsMatch(cell)))
      return {.reason = TimingSelectionReason::incomplete_approval};
    delivery[index] = cell.worst_delivery_us;
  }

  for (const auto present : seen)
    if (!present) return {.reason = TimingSelectionReason::incomplete_approval};

  std::array<const MeasuredTimingPair*, a2TimingShapeCellCount> pairs{};
  const auto excluded = [](const MeasuredTimingPair& pair) constexpr {
    return pair.workerUnavailableSha256 != std::array<std::uint8_t, 32>{};
  };
  const MeasuredTimingPair* workerEvidence = nullptr;
  for (const auto& pair : approval->timings) {
    if (excluded(pair)) {
      if (pair.single.submission_allowance_ns || pair.single.shortest_outer_gap_ns ||
          pair.four.submission_allowance_ns || pair.four.shortest_outer_gap_ns ||
          (workerEvidence && workerEvidence->workerUnavailableSha256 != pair.workerUnavailableSha256))
        return {.reason = TimingSelectionReason::inconsistent_approval};
      workerEvidence = &pair;
    } else if (!completeLane(pair.single) || !completeLane(pair.four)) {
      return {.reason = TimingSelectionReason::incomplete_approval};
    }
    if (!a2TimingRate(pair.sample_rate) || !a2TimingBlock(pair.block_frames))
      return {.reason = TimingSelectionReason::unsupported_profile};
    const auto index = a2TimingShapeIndex(pair.sample_rate, pair.block_frames);
    if (pairs[index]) return {.reason = TimingSelectionReason::incomplete_approval};
    pairs[index] = &pair;
  }

  for (const auto* pair : pairs)
    if (!pair) return {.reason = TimingSelectionReason::incomplete_approval};

  // Both fixed-size tables now cover every key exactly once.
  const auto shape = a2TimingShapeIndex(hostRate, frames);
  const auto singleIndex = a2TimingShapeCellCount + a2TimingRateIndex(hostRate);
  const auto& selected = *pairs[shape];
  if (excluded(selected))
    return {.reason = TimingSelectionReason::worker_deadline_missed};
  if (failed[shape] || failed[singleIndex])
    return {.reason = TimingSelectionReason::failed_cell};
  const auto singleAtRate = delivery[singleIndex];
  const auto worstDelivery = std::max(delivery[shape], singleAtRate);
  const auto submissionAllowance =
      std::max(selected.single.submission_allowance_ns, selected.four.submission_allowance_ns);
  const auto shortestOuterGap =
      std::min(selected.single.shortest_outer_gap_ns, selected.four.shortest_outer_gap_ns);
  const auto prepared = measuredCallbackTiming(
      rate, frames, 48000.0, lead,
      {.worst_delivery_us = worstDelivery,
       .submission_allowance_ns = submissionAllowance,
       .shortest_host_gap_ns = shortestOuterGap});
  if (!prepared) return {.reason = TimingSelectionReason::deadline_too_tight};
  return {.valid = true,
          .reason = TimingSelectionReason::selected,
          .timing = prepared,
          .worst_delivery_us = worstDelivery,
          .submission_allowance_ns = submissionAllowance,
          .shortest_outer_gap_ns = shortestOuterGap};
}

// Record filenames already include the kind. A second entry for the same
// filename would make the approved handoff data depend on table order.
constexpr SelectedMeasuredTiming selectApprovedTiming(
    std::span<const MeasuredTimingApproval> approvals, std::string_view recordId,
    std::string_view approvedDigest, std::string_view tierId, double rate,
    std::uint32_t frames, std::uint32_t lead) noexcept {
  const MeasuredTimingApproval* match = nullptr;
  for (const auto& approval : approvals) {
    if (approval.recordId != recordId) continue;
    if (match) return {.reason = TimingSelectionReason::inconsistent_approval};
    match = &approval;
  }
  return selectMeasuredTiming(match, recordId, approvedDigest, tierId, rate, frames, lead);
}

} // namespace t3k::a2
