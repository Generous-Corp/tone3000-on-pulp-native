#include "A2CallbackTiming.hpp"
#include "A2CallbackWindow.hpp"
#include "A2GpuStatus.hpp"
#include "A2TimingSelection.hpp"
#include "ChainRate.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <numeric>
#include <semaphore>
#include <string>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {

struct CellExpectation {
  std::uint32_t rate;
  std::uint32_t host_frames;
  std::uint32_t callbacks_per_gap;
  std::uint32_t first_block_callback;
  std::uint32_t maximum_blocks;
};

constexpr std::array<CellExpectation, 9> expected_cells{
    CellExpectation{44'100, 32, 3, 3, 1},
    CellExpectation{44'100, 64, 1, 1, 1},
    CellExpectation{44'100, 128, 1, 0, 2},
    CellExpectation{48'000, 32, 4, 3, 1},
    CellExpectation{48'000, 64, 2, 1, 1},
    CellExpectation{48'000, 128, 1, 0, 1},
    CellExpectation{96'000, 32, 8, 7, 1},
    CellExpectation{96'000, 64, 4, 3, 1},
    CellExpectation{96'000, 128, 2, 1, 1},
};

void require(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

void checkWindowStateInterleavings() {
  using Recorder = t3k::a2::CallbackWindow;
  const auto at = [](std::uint64_t stamp) { return [stamp]() noexcept { return stamp; }; };
  // Enumerate all 7! event orders. The first 511 rows make the held writer
  // the completion callback when it reaches the armed window.
  std::array<int, 7> order{0, 1, 2, 3, 4, 5, 6};
  std::size_t orders = 0;
  do {
    Recorder window;
    std::unique_ptr<Recorder::Writer> writer;
    std::vector<std::unique_ptr<Recorder::Window>> detached;
    bool accepted = false, sawComplete = false, completeFailed = false;
    for (const int event : order) {
      switch (event) {
      case 0: { // Callback write step.
        auto candidate = std::make_unique<Recorder::Writer>(window.begin(at(2)));
        if (*candidate) { accepted = true; writer = std::move(candidate); }
        break;
      }
      case 1: writer.reset(); break; // Callback complete.
      case 2: window.markFailed(); break; // Readiness clear.
      case 3: // Worker publish.
        require(window.arm(1, 48000, 128), "interleaving publication failed");
        for (int row = 0; row < 511; ++row) {
          auto seed = window.begin(at(2));
          require(static_cast<bool>(seed), "interleaving seed row was lost");
        }
        break;
      case 4: // Worker take.
      case 5: { // Release or reprepare detachment.
        auto result = window.take(true);
        if (result) detached.push_back(std::move(result));
        break;
      }
      case 6: window.markFailed(); break; // Late nonlive callback.
      }
      if (window.finished()) {
        if (!sawComplete) { completeFailed = window.completedFailed(); sawComplete = true; }
        else require(window.completedFailed() == completeFailed,
                     "a completed verdict changed before collection");
      }
    }
    writer.reset();
    if (auto last = window.take(true)) detached.push_back(std::move(last));
    require(window.idle() && !window.take(true), "window state remained stuck after all event orders");
    std::size_t retained = 0;
    for (const auto& result : detached) {
      retained += result->count;
      require(result->count <= result->target &&
                  (result->count != result->target || !result->failed || !sawComplete || completeFailed),
              "detached completion gained a late failed verdict");
      if (sawComplete && result->count == result->target)
        require(result->failed == completeFailed, "detached completed verdict changed");
    }
    require(retained == 511 + static_cast<std::size_t>(accepted), "completed callback rows were lost");
    ++orders;
  } while (std::next_permutation(order.begin(), order.end()));
  require(orders == 5040, "not every callback/control ordering was checked");

  // Astra: completion -> collection -> late nonlive callback cannot fail a healthy capture.
  {
    Recorder window;
    require(window.arm(1, 48000, 128), "completion-freeze arm failed");
    for (int i = 0; i < 512; ++i) { auto writer = window.begin(at(2)); require(bool(writer), "completion row"); }
    require(window.finished() && !window.completedFailed(), "healthy completion was not published");
    auto taken = window.take();
    window.markFailed();
    require(taken && taken->count == 512 && !taken->failed && window.idle(),
            "completion -> take -> late callback changed the verdict");
  }
  // Astra: rollback after a raced writer or a completed callback must retain rows.
  for (const bool completeBeforeRollback : {false, true}) {
    Recorder window;
    require(window.arm(1, 48000, 128), "rollback arm failed");
    for (int i = 0; i < 511; ++i) { auto seed = window.begin(at(2)); require(bool(seed), "rollback seed"); }
    {
      auto writer = window.begin(at(2));
      require(bool(writer), "rollback writer did not acquire the ticket");
      if (!completeBeforeRollback) {
        window.markFailed();
        require(!window.rollbackEmpty(), "rollback discarded an owned callback");
      }
    }
    if (completeBeforeRollback)
      require(!window.rollbackEmpty(), "rollback discarded a completed callback");
    auto taken = window.take();
    require(taken && taken->count == 512 && taken->failed == !completeBeforeRollback,
            "raced callback rows or the completion verdict were lost");
  }
  {
    Recorder window;
    require(window.arm(1, 48000, 128), "partial rollback arm failed");
    { auto writer = window.begin(at(2)); require(bool(writer), "partial rollback writer failed"); }
    require(!window.rollbackEmpty(), "rollback discarded an already finished partial callback");
    auto partial = window.take(true);
    require(partial && partial->count == 1 && window.idle(),
            "partial callback was not collectable after refused rollback");
  }
  // Astra: a ticket cannot be observed before the final publication check.
  {
    Recorder window;
    bool visible = false;
    require(!window.arm(1, 48000, 128, [&]() noexcept {
      visible = bool(window.begin(at(2)));
      return false;
    }) && !visible && window.idle() && !window.take(true),
            "prepublication callback observed a refused ticket");
    require(window.arm(1, 48000, 128) && window.rollbackEmpty() && window.idle(),
            "empty-only rollback left a ticket armed");
  }
}

void checkCallbackWindows() {
  using Recorder = t3k::a2::CallbackWindow;
  const auto at = [](std::uint64_t stamp) { return [stamp]() noexcept { return stamp; }; };
  std::array<Recorder, 4> lanes;
  auto& first = lanes.front();
  bool readClock = false;
  auto inactive = first.begin([&]() noexcept { readClock = true; return 7u; });
  require(first.idle() && !inactive && !readClock && !first.take(true),
          "unrequested timing collection");
  require(!first.arm(0, 44100, 32) && !first.arm(1, 44101, 128) &&
              !first.arm(1, 48000, 256), "unsupported timing window");
  for (const auto& cell : expected_cells) {
    constexpr std::uint64_t start = 1'000'000;
    for (auto& lane : lanes) {
      require(lane.arm(start, cell.rate, cell.host_frames) && !lane.idle(),
              "timing request not armed");
      require(!lane.begin(at(start - 1)) && !lane.take(), "window included a callback before the request");
    }
    const unsigned count = cell.rate == 44100 ? 588 : 512;
    for (unsigned index = 0; index < count; ++index) {
      for (unsigned i = 0; i < lanes.size(); ++i) {
        auto& lane = lanes[i];
        auto writer = lane.begin(at(start + 100 * index + i));
        require(writer && !lane.take(true) && !lane.begin(at(start)), "callback lost exclusive ownership");
        auto& row = writer.block();
        row.frames = cell.host_frames;
        row.endNs = row.startNs + 5;
        row.before.gpuBlocks = index + 1000 * i;
        row.after.gpuBlocks = row.before.gpuBlocks + 1;
        // Failures are observations too. Never resample them away.
        row.after.protectedAudio = i == 3 && index == 7;
      }
    }
    for (unsigned i = 0; i < lanes.size(); ++i) {
      auto& lane = lanes[i];
      require(!lane.begin(at(start)) && !lane.arm(start, 44100, 32),
              "overwrote completed timing evidence");
      auto snapshot = lane.take();
      require(snapshot && snapshot->count == count && snapshot->target == count &&
                  snapshot->rate == cell.rate && snapshot->frames == cell.host_frames &&
                  snapshot->earliestNs == start && lane.idle() && !lane.take(),
              "timing window was incomplete or consumed twice");
      const auto scaled = std::uint64_t{count} * snapshot->frames * 48000;
      require(scaled % (cell.rate * 128) == 0 && scaled / (cell.rate * 128) >= 2,
              "measurement must span multiple whole model quanta");
      for (unsigned j = 0; j < count; ++j) {
        const auto& row = snapshot->blocks[j];
        require(row.startNs == start + 100 * j + i && row.endNs == row.startNs + 5 &&
                    row.frames == cell.host_frames && row.before.gpuBlocks == j + 1000 * i &&
                    row.after.gpuBlocks == row.before.gpuBlocks + 1 &&
                    row.after.protectedAudio == (i == 3 && j == 7),
                "changed, reordered or cross-instance timing evidence");
      }
    }
  }
  require(first.arm(10, 48000, 128), "could not rearm the first lane");
  { auto unfinished = first.begin(at(12)); }
  require(!first.take(), "partial timing evidence reported complete");
  auto partial = first.take(true);
  require(partial && partial->count == 1 && partial->target > 1 &&
              partial->blocks[0].startNs == 12 && !partial->blocks[0].endNs && first.idle(),
          "a partial callback disappeared or acquired a false end time");
}

// Force both cancellation races with a real writer. Only the fixture uses
// semaphores. Nothing signals from the writer after its final block update.
void checkCallbackHandoff() {
  t3k::a2::CallbackWindow lane;
  std::binary_semaphore entered(0), resume(0);
  require(lane.arm(1, 48000, 32), "initial arm failed");
  bool staleAccepted = false, freshAccepted = false;
  std::thread audio([&] {
    {
      auto stale = lane.begin([&]() noexcept {
        entered.release();
        resume.acquire();
        return 100u;
      });
      staleAccepted = static_cast<bool>(stale);
    }
    auto active = lane.begin([]() noexcept { return 101u; });
    freshAccepted = static_cast<bool>(active);
    entered.release();
    resume.acquire();
    if (active) active.block().endNs = 135;
  });
  entered.acquire();
  auto cancelled = lane.take(true);
  const bool armed = lane.arm(2, 44100, 128);
  resume.release();
  entered.acquire();
  auto busy = lane.take(true);
  resume.release();
  // Read before joining. Only the handoff itself can publish endNs to us.
  const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  auto result = lane.take(true);
  while (!result && std::chrono::steady_clock::now() < limit) {
    std::this_thread::yield();
    result = lane.take(true);
  }
  const bool published = result && result->count == 1 && result->rate == 44100 &&
                         result->blocks[0].startNs == 101 && result->blocks[0].endNs == 135;
  audio.join();
  require(cancelled && cancelled->count == 0 && armed && !staleAccepted && freshAccepted && !busy &&
              published && lane.idle(), "control and writer crossed timing windows");
}

// Synthetic unit data only. Follow the producer's interleaved calibration
// order, and deliberately put the separate handoff pairs in reverse order.
t3k::a2::MeasuredTimingApproval syntheticTimingApproval() {
  using namespace t3k::a2;
  MeasuredTimingApproval approval{.recordId = "record", .sha256 = "digest", .tierId = "lite"};
  const auto cell = [](std::uint32_t rate, std::uint32_t frames, std::uint32_t instances,
                       std::uint64_t delivery) {
    const auto callbacks = rate == 44'100 && frames == 128 ? 103'359ULL : 112'500ULL;
    return MeasuredTimingCell{rate, frames, instances, delivery, callbacks, 112'500ULL * instances, true};
  };
  approval.cells = {
      cell(48'000, 128, 4, 5), cell(48'000, 128, 1, 1), cell(48'000, 64, 4, 4),
      cell(44'100, 128, 4, 4), cell(44'100, 128, 1, 8), cell(44'100, 64, 4, 9),
      cell(48'000, 32, 4, 3),  cell(44'100, 32, 4, 5), cell(96'000, 128, 4, 8),
      cell(96'000, 128, 1, 7), cell(96'000, 64, 4, 6), cell(96'000, 32, 4, 5)};
  for (std::size_t i = 0; i < expected_cells.size(); ++i) {
    const auto& shape = expected_cells[i];
    MeasuredTimingPair pair{shape.rate, shape.host_frames,
                            {7 + i, 2'100'000 - i * 100'000},
                            {6 + i, 2'000'000 - i * 100'000}};
    if (i % 2) std::swap(pair.single, pair.four);
    approval.timings[expected_cells.size() - 1 - i] = pair;
  }
  return approval;
}

void checkMeasuredTimingSelector() {
  using namespace t3k::a2;
  using Reason = TimingSelectionReason;
  const auto approval = syntheticTimingApproval();
  const std::array approvals{approval};
  constexpr std::array<unsigned, 9> worst{8, 9, 8, 3, 4, 5, 7, 7, 8};
  constexpr std::array<unsigned, 9> callbacksUntilDue{18, 9, 4, 20, 10, 5, 40, 20, 10};
  for (std::size_t i = 0; i < expected_cells.size(); ++i) {
    const auto& shape = expected_cells[i];
    const auto selected = selectApprovedTiming(approvals, "record", "digest", "lite",
                                                shape.rate, shape.host_frames, a2LeadBlocks);
    require(selected && selected.reason == Reason::selected,
            "complete measured timing approval was rejected");
    const auto& timing = selected.timing;
    const std::uint64_t allowance = 7 + i, shortest = 2'000'000 - i * 100'000;
    require(selected.worst_delivery_us == worst[i] && selected.submission_allowance_ns == allowance &&
                selected.shortest_outer_gap_ns == shortest && timing.host_block_frames == shape.host_frames &&
                timing.host_sample_rate == shape.rate && timing.max_blocks_per_callback == shape.maximum_blocks,
            "timing selector did not combine the measured envelopes");

    // The window is for each outer callback. Dispatches can be many callbacks apart.
    const auto required = worst[i] * 1'200 + allowance;
    const auto due = callbacksUntilDue[i];
    const auto low = (required + due - 1) / due;
    const auto high = std::min<std::uint64_t>(shortest, 1'000'000'000ULL * shape.host_frames / shape.rate);
    const auto steady = timing.steady_callback_gap_ns;
    require(low < steady && steady < high && due * steady > required &&
                steady == low + (high - low) / 2 &&
                timing.min_callback_gap_ns == steady * shape.callbacks_per_gap,
            "timing selector did not preserve a strict measured window");
  }
}

void checkPriorFailures() {
  using namespace t3k::a2;
  // The miss moved between rates and blocks on two runs. Neither a
  // replacement record nor a stale timing approval can reopen this tier.
  const auto select = [](std::string_view id, std::string_view tier, std::string_view digest,
                         unsigned rate, unsigned frames) {
    auto later = syntheticTimingApproval();
    later.recordId = id;
    later.tierId = tier;
    later.sha256 = digest;
    const std::array approvals{later};
    return selectApprovedTiming(approvals, id, digest, tier, rate, frames, a2LeadBlocks);
  };
  for (const auto digest : {"replacement-a", "replacement-b"}) {
    for (const auto& cell : expected_cells) {
      for (const bool lite : {false, true}) {
        const auto id = lite ? "MacBookPro18,4-26C62-lite.json" : "MacBookPro18,4-26C62-full.json";
        const auto tier = lite ? "lite" : "full";
        const auto reason = lite ? "unstable_lite_tier" : "unstable_full_tier";
        const auto result = select(id, tier, digest, cell.rate, cell.host_frames);
        require(!result && timingSelectionReasonName(result.reason) == reason,
                "a new digest reopened a held tier");
        const auto message = t3k::explainA2Gpu(reason);
        require(message.detail.find(lite ? "A2 Lite" : "A2 Full") != std::string_view::npos &&
                    message.detail.find("Using CPU") != std::string_view::npos &&
                    message.summary == (lite ? "A2 Lite on CPU" : "A2 Full on CPU"),
                "held tier did not explain CPU fallback");
        const auto absent = selectApprovedTiming({}, id, digest, tier, cell.rate, cell.host_frames, a2LeadBlocks);
        require(!absent && absent.reason == result.reason,
                "omitted timing row lost the CPU fallback explanation");
        const auto other = lite ? "Mac17,7-26C62-lite.json" : "Mac17,7-26C62-full.json";
        const auto newer = lite ? "MacBookPro18,4-26C63-lite.json" : "MacBookPro18,4-26C63-full.json";
        require(select(other, tier, digest, cell.rate, cell.host_frames).valid &&
                    select(newer, tier, digest, cell.rate, cell.host_frames).valid,
                "prior failures blocked an unrelated Mac or OS build");
      }
    }
  }
}

void checkTimingApprovalIdentity() {
  using namespace t3k::a2;
  using Reason = TimingSelectionReason;
  const auto approval = syntheticTimingApproval();
  auto full = approval;
  full.recordId = "second";
  full.tierId = "full";
  const std::array both{approval, full};
  const auto lookup = [&](std::string_view id, std::string_view digest, std::string_view kind) {
    return selectApprovedTiming(both, id, digest, kind, 48'000, 128, a2LeadBlocks);
  };
  require(lookup("second", "digest", "full").valid,
          "Full timing was not selected by kind");
  require(selectApprovedTiming({}, "record", "digest", "lite", 44'100, 32, a2LeadBlocks).reason ==
              Reason::missing_approval &&
              lookup("absent", "digest", "lite").reason == Reason::missing_approval,
          "missing measured approval was accepted");
  require(lookup("record", "other", "lite").reason == Reason::identity_mismatch &&
              lookup("record", "digest", "full").reason == Reason::identity_mismatch &&
              selectMeasuredTiming(&approval, "other", "digest", "lite", 44'100, 32).reason ==
                  Reason::identity_mismatch,
          "record, digest or kind mismatch was accepted");
  const std::array duplicate{approval, approval};
  require(selectApprovedTiming(duplicate, "record", "digest", "lite", 44'100, 32, a2LeadBlocks).reason ==
              Reason::inconsistent_approval, "ambiguous timing approval was accepted");
  auto perModel = approval;
  perModel.tierId = "tone3000-a2-lite-0-download";
  require(selectMeasuredTiming(&perModel, "record", "digest", perModel.tierId, 44'100, 32).reason ==
              Reason::identity_mismatch, "per-download timing was accepted");
  require(selectMeasuredTiming(&approval, "record", "digest", "lite", 88'200, 32).reason ==
              Reason::unsupported_profile &&
              selectMeasuredTiming(&approval, "record", "digest", "lite", 48'000.5, 32).reason ==
              Reason::unsupported_profile &&
              selectMeasuredTiming(&approval, "record", "digest", "lite", 44'100, 32, 2).reason ==
              Reason::unsupported_profile, "unsupported host profile or lead was accepted");

  const auto fullLease = t3k::explainA2Gpu("capacity_full");
  const auto fullHost = t3k::explainA2Gpu("stream_capacity");
  require(fullLease.summary == "A2 GPU full" && fullLease.summary == fullHost.summary &&
              fullLease.detail == fullHost.detail && fullLease.detail.find("Using CPU") != std::string_view::npos,
          "lease and host must both explain the A2 stream limit and CPU fallback");

  for (const auto why : {Reason::missing_approval, Reason::identity_mismatch, Reason::incomplete_approval,
                         Reason::failed_cell, Reason::inconsistent_approval,
                         Reason::unsupported_profile, Reason::deadline_too_tight}) {
    const auto explanation = t3k::explainA2Gpu(timingSelectionReasonName(why));
    require(!explanation.summary.empty() && explanation.summary != t3k::explainA2Gpu("unknown").summary &&
                explanation.detail.find("Using CPU") != std::string_view::npos,
            "timing refusal lost its CPU status");
  }
  require(timingSelectionReasonName(Reason::identity_mismatch) == "timing_approval_mismatch" &&
              timingSelectionReasonName(Reason::missing_approval) == "no_timing_approval" &&
              timingSelectionReasonName(Reason::failed_cell) == "failed_cell",
          "missing and mismatched timing evidence must remain distinct");
  const auto failedCell = t3k::explainA2Gpu("failed_cell");
  require(failedCell.detail.find("did not qualify") != std::string_view::npos,
          "failed-cell fallback must describe an unqualified setup");
}

t3k::a2::MeasuredTimingCell& findCell(t3k::a2::MeasuredTimingApproval& candidate,
                                      std::uint32_t rate, std::uint32_t frames,
                                      std::uint32_t instances) {
  for (auto& cell : candidate.cells)
    if (cell.sample_rate == rate && cell.block_frames == frames && cell.instances == instances)
      return cell;
  throw std::runtime_error("synthetic approval is missing a calibration key");
}

void checkWorkerExclusions() {
  using namespace t3k::a2;
  using Reason = TimingSelectionReason;
  auto approval = syntheticTimingApproval();
  const auto select = [&](const MeasuredTimingPair& pair) {
    return selectMeasuredTiming(&approval, "record", "digest", "lite", pair.sample_rate, pair.block_frames);
  };
  auto& excluded = approval.timings[4]; // 48 kHz / 64, distinct from the 128-frame baseline
  auto& other = approval.timings[2];
  excluded.four = {};
  excluded.single = {};
  require(select(other).reason == Reason::incomplete_approval, "Zero timings passed without evidence");
  excluded.workerUnavailableSha256.back() = 1;
  const auto result = select(excluded);
  require(!result && result.reason == Reason::worker_deadline_missed && select(other).valid,
          "Worker exclusion was lost or leaked to another shape");
  auto held = approval;
  held.recordId = "MacBookPro18,4-26C62-full.json";
  held.tierId = "full";
  const auto denied = selectMeasuredTiming(&held, held.recordId, held.sha256, held.tierId,
                                           excluded.sample_rate, excluded.block_frames);
  require(!denied && denied.reason == Reason::unstable_full_tier,
          "A worker exclusion masked the held Full tier");
  const std::array approvals{held};
  // A held tier must keep its refusal even with an obsolete worker lead.
  for (const auto lead : {a2LeadBlocks, 3u}) {
    const auto lookup = selectApprovedTiming(approvals, held.recordId, held.sha256, held.tierId,
                                             excluded.sample_rate, excluded.block_frames, lead);
    require(!lookup && lookup.reason == denied.reason,
            "The linked approval lookup lost the held Full refusal");
  }
  const auto explanation = t3k::explainA2Gpu(timingSelectionReasonName(result.reason));
  require(explanation.detail.find("Using CPU") != std::string_view::npos &&
              explanation.summary == "A2 worker test failed" &&
              explanation.summary != t3k::explainA2Gpu("deadline_missed").summary,
          "Worker qualification failure must be distinct from a live audio deadline miss");
  for (const auto instances : {1u, 4u}) {
    auto& cell = findCell(approval, excluded.sample_rate,
                          instances == 1 ? 128 : excluded.block_frames, instances);
    cell.passed = false;
    const auto overlap = select(excluded);
    require(!overlap && overlap.reason == Reason::worker_deadline_missed,
            "A failed calibration dependency masked the worker exclusion");
    require(select(approval.timings[3]).reason == (instances == 1 ? Reason::failed_cell : Reason::selected),
            "Worker denial changed eligibility at another block size");
    cell.passed = true;
  }
  const auto checksum = a2TimingTableChecksum(std::span(&approval, 1));
  excluded.workerUnavailableSha256.front() = 42;
  require(checksum != a2TimingTableChecksum(std::span(&approval, 1)),
          "Worker evidence is absent from the linked checksum");
  excluded.single.shortest_outer_gap_ns = 1;
  require(select(other).reason == Reason::inconsistent_approval, "Mixed worker measurements were accepted");
  excluded.single = {};
  other.single = {};
  other.four = {};
  other.workerUnavailableSha256.front() = 1;
  require(select(excluded).reason == Reason::inconsistent_approval,
          "Conflicting worker manifests admitted");
  other.workerUnavailableSha256 = excluded.workerUnavailableSha256;
  require(select(other).reason == Reason::worker_deadline_missed && select(approval.timings[0]).valid,
          "Different exclusions from one worker run did not compose");
}

void checkFailedCellDependencies() {
  using namespace t3k::a2;
  using Reason = TimingSelectionReason;
  const auto approval = syntheticTimingApproval();
  const auto select = [](const MeasuredTimingApproval& candidate, std::uint32_t rate,
                         std::uint32_t frames) {
    return selectMeasuredTiming(&candidate, "record", "digest", "lite", rate, frames);
  };

  // A failed four-stream observation is retained as-is and rejects that exact
  // shape, even when the active host has only one stream. Other shapes remain
  // independently selectable when their own dependencies pass.
  for (std::size_t i = 0; i < expected_cells.size(); ++i) {
    const auto& shape = expected_cells[i];
    auto failedFour = approval;
    auto& four = findCell(failedFour, shape.rate, shape.host_frames, 4);
    four.worst_delivery_us = 0;
    four.paced_callbacks = 0;
    four.paced_quanta = 0;
    four.passed = false;
    require(select(failedFour, shape.rate, shape.host_frames).reason == Reason::failed_cell,
            "failed four-stream cell was accepted for its exact shape");
    const auto& unrelated = expected_cells[(i + 1) % expected_cells.size()];
    require(select(failedFour, unrelated.rate, unrelated.host_frames).valid,
            "an unrelated failed four-stream cell blocked a measured shape");
  }

  auto multiple = approval;
  for (const auto [rate, frames, instances] : {
           std::array<std::uint32_t, 3>{48'000, 64, 4},
           std::array<std::uint32_t, 3>{96'000, 128, 1}}) {
    auto& failed = findCell(multiple, rate, frames, instances);
    failed.passed = false;
    failed.worst_delivery_us = 0;
    failed.paced_callbacks = 0;
    failed.paced_quanta = 0;
  }
  for (const auto& shape : expected_cells) {
    const bool excluded = shape.rate == 96'000 ||
                          (shape.rate == 48'000 && shape.host_frames == 64);
    const auto result = select(multiple, shape.rate, shape.host_frames);
    require(result.reason == (excluded ? Reason::failed_cell : Reason::selected),
            "two independent failures changed the wrong set of shapes");
  }
  findCell(multiple, 48'000, 64, 4).worst_delivery_us = 0;
  findCell(multiple, 48'000, 64, 4).paced_callbacks = 0;
  findCell(multiple, 48'000, 64, 4).paced_quanta = 1;
  require(select(multiple, 44'100, 128).reason == Reason::inconsistent_approval,
          "contradictory failed delivery fields escaped the structural audit");

  // The only single-stream observation is the 128-frame baseline for a rate.
  // It is a dependency of every block at that rate, including four streams.
  for (const auto rate : {44'100u, 48'000u, 96'000u}) {
    auto failedSingle = approval;
    auto& single = findCell(failedSingle, rate, 128, 1);
    single.worst_delivery_us = 0;
    single.paced_callbacks = 0;
    single.paced_quanta = 0;
    single.passed = false;
    for (const auto frames : {32u, 64u, 128u})
      require(select(failedSingle, rate, frames).reason == Reason::failed_cell,
              "failed single-stream baseline did not disqualify its whole rate");
    const auto unrelatedRate = rate == 44'100 ? 48'000 : 44'100;
    require(select(failedSingle, unrelatedRate, 32).valid,
            "an unrelated failed single-stream rate blocked a measured shape");
  }
}

void checkFailedObservationBounds() {
  using namespace t3k::a2;
  using Reason = TimingSelectionReason;
  const auto approval = syntheticTimingApproval();
  const auto select = [](const MeasuredTimingApproval& candidate, std::uint32_t rate,
                         std::uint32_t frames) {
    return selectMeasuredTiming(&candidate, "record", "digest", "lite", rate, frames);
  };

  // A malformed passing count anywhere invalidates the entire approval.
  for (std::size_t i = 0; i < approval.cells.size(); ++i) {
    auto shortRun = approval;
    --shortRun.cells[i].paced_callbacks;
    require(!select(shortRun, 48'000, 32).valid, "short passing callback count accepted");
    auto longRun = approval;
    ++longRun.cells[i].paced_callbacks;
    require(!select(longRun, 48'000, 32).valid, "long passing callback count accepted");
    if (approval.cells[i].instances == 4) {
      auto uneven = approval;
      ++uneven.cells[i].paced_quanta;
      require(!select(uneven, 48'000, 32).valid, "uneven four-stream total accepted");
    }
  }
  auto longer = approval;
  auto& extended = findCell(longer, 44'100, 128, 1);
  extended.paced_callbacks += 147;
  extended.paced_quanta += 160;
  require(select(longer, 44'100, 128).valid, "longer in-phase observation rejected");

  // A failed unrelated cell still has to describe a reachable observation.
  // Zero measured callbacks cannot account for a full four-lane delivery.
  auto impossible = approval;
  auto& unrelated = findCell(impossible, 48'000, 64, 4);
  unrelated.passed = false;
  unrelated.worst_delivery_us = 9;
  unrelated.paced_callbacks = 0;
  unrelated.paced_quanta = 450'000;
  require(select(impossible, 44'100, 32).reason == Reason::inconsistent_approval,
          "an unrelated impossible failed count was ignored by selection");

  // Failed runs may stop before any measured return or after their first
  // measured submission. Both zero and early partial observations remain
  // representable.
  auto zero = approval;
  auto& zeroCell = findCell(zero, 48'000, 64, 4);
  zeroCell.passed = false;
  zeroCell.worst_delivery_us = 0;
  zeroCell.paced_callbacks = 0;
  zeroCell.paced_quanta = 0;
  require(select(zero, 44'100, 32).valid, "a valid zero failed observation blocked selection");
  auto early = approval;
  auto& earlyCell = findCell(early, 48'000, 64, 4);
  earlyCell.passed = false;
  earlyCell.worst_delivery_us = 9;
  earlyCell.paced_callbacks = 1;
  earlyCell.paced_quanta = 1;
  require(select(early, 44'100, 32).valid, "a valid early failed observation blocked selection");
  earlyCell.paced_callbacks = 0;
  earlyCell.paced_quanta = 3;
  require(select(early, 44'100, 32).valid, "partial first four-stream refusal was lost");
  earlyCell.paced_quanta = 4;
  require(!select(early, 44'100, 32), "refused terminal submission counted a full callback");
  earlyCell.paced_callbacks = 1'081;
  earlyCell.paced_quanta = 4'324;
  require(select(early, 44'100, 32).valid, "observed four-stream failure was lost");
  earlyCell.paced_quanta -= 13;
  require(!select(early, 44'100, 32), "more than three missing deliveries per stream");
  auto earlyDouble = approval;
  auto& earlyDoubleCell = findCell(earlyDouble, 44'100, 128, 4);
  earlyDoubleCell.passed = false;
  earlyDoubleCell.worst_delivery_us = 9;
  earlyDoubleCell.paced_callbacks = 6;
  earlyDoubleCell.paced_quanta = 28;
  require(select(earlyDouble, 44'100, 32).valid,
          "a valid two-quantum callback phase was rejected");

  earlyDoubleCell.paced_callbacks = 5;
  earlyDoubleCell.paced_quanta = 27;
  require(select(earlyDouble, 44'100, 32).valid, "partial two-quantum refusal was lost");
  ++earlyDoubleCell.paced_quanta;
  require(!select(earlyDouble, 44'100, 32), "uncounted complete double callback accepted");
  earlyDoubleCell.paced_callbacks = 1;
  earlyDoubleCell.paced_quanta = 8;
  require(!select(earlyDouble, 44'100, 32), "double submission assumed at a single phase");

  // At 44.1 kHz / 128 frames the measured phase can submit two quanta in a
  // callback. The 375-quantum warmup and 112,500 measured-quanta budget cap
  // four lanes at 103,359 shared callbacks. A refused terminal callback is
  // not counted, and a total-quanta overshoot is never representable.
  auto terminal = approval;
  auto& terminalCell = findCell(terminal, 44'100, 128, 4);
  terminalCell.passed = false;
  terminalCell.worst_delivery_us = 9;
  terminalCell.paced_callbacks = 103'359;
  terminalCell.paced_quanta = 450'000;
  require(select(terminal, 44'100, 32).valid,
          "a valid partially completed terminal capacity blocked selection");
  ++terminalCell.paced_callbacks;
  require(select(terminal, 44'100, 32).reason == Reason::inconsistent_approval,
          "an impossible 44.1 kHz / 128-frame terminal capacity was accepted");
  terminalCell.paced_callbacks = 103'359;
  ++terminalCell.paced_quanta;
  require(select(terminal, 44'100, 32).reason == Reason::inconsistent_approval,
          "a failed observation exceeded the total measurement budget");
}

void checkTimingEvidence() {
  using namespace t3k::a2;
  using Reason = TimingSelectionReason;
  const auto approval = syntheticTimingApproval();
  // Structural corruption anywhere invalidates the matrix, even outside the requested rate.
  const auto reason = [](const MeasuredTimingApproval& candidate) {
    return selectMeasuredTiming(&candidate, "record", "digest", "lite", 44'100, 32).reason;
  };
  auto bad = approval;
  bad.cells[9] = bad.cells[1];
  require(reason(bad) == Reason::incomplete_approval, "duplicate single-stream rate was accepted");
  bad = approval;
  bad.cells.back() = bad.cells[10];
  require(reason(bad) == Reason::incomplete_approval, "duplicate four-stream shape was accepted");
  bad = approval;
  bad.cells[9].block_frames = 64;
  require(reason(bad) == Reason::inconsistent_approval, "report-only single replaced a record cell");
  bad = approval;
  bad.cells[9].block_frames = 0;
  require(reason(bad) == Reason::unsupported_profile, "invented rate envelope was accepted");
  bad = approval;
  bad.cells[9].instances = 2;
  require(reason(bad) == Reason::inconsistent_approval, "unmeasured stream count was accepted");
  bad = approval;
  auto& unrelatedBaseline = findCell(bad, 96'000, 128, 1);
  unrelatedBaseline.passed = false;
  unrelatedBaseline.worst_delivery_us = 0;
  unrelatedBaseline.paced_callbacks = 0;
  unrelatedBaseline.paced_quanta = 0;
  require(reason(bad) == Reason::selected, "unrelated failed baseline blocked 44.1 kHz");
  bad = approval;
  auto& baseline = findCell(bad, 44'100, 128, 1);
  baseline.passed = false;
  baseline.worst_delivery_us = 8;
  baseline.paced_callbacks = 1;
  baseline.paced_quanta = 1;
  require(reason(bad) == Reason::failed_cell, "failed single-stream cell was accepted");
  baseline.worst_delivery_us = 0;
  baseline.paced_callbacks = 0;
  baseline.paced_quanta = 0;
  require(reason(bad) == Reason::failed_cell,
          "a failed observation with short counts was treated as missing");
  findCell(bad, 96'000, 64, 4) = baseline;
  require(reason(bad) == Reason::incomplete_approval,
          "duplicate failed calibration key was accepted");
  bad = approval;
  --bad.cells[9].paced_callbacks;
  require(reason(bad) == Reason::incomplete_approval, "short calibration run was accepted");
  bad = approval;
  --bad.cells[10].paced_quanta;
  require(reason(bad) == Reason::incomplete_approval, "too few quanta per stream were accepted");
  bad = approval;
  bad.cells[10].worst_delivery_us = 0;
  require(reason(bad) == Reason::incomplete_approval, "missing calibration delivery was accepted");
  bad = approval;
  bad.timings.front() = bad.timings[1];
  require(reason(bad) == Reason::incomplete_approval, "duplicate handoff shape was accepted");
  for (bool single : {false, true}) {
    bad = approval;
    auto& lane = single ? bad.timings.front().single : bad.timings.front().four;
    lane.submission_allowance_ns = 0;
    require(reason(bad) == Reason::incomplete_approval, "missing worker allowance was accepted");
    bad = approval;
    lane.shortest_outer_gap_ns = 0;
    require(reason(bad) == Reason::incomplete_approval, "missing outer gap was accepted");
  }

  bad = approval;
  bad.cells[5].worst_delivery_us = UINT64_MAX;
  require(selectMeasuredTiming(&bad, "record", "digest", "lite", 44'100, 64).reason ==
              Reason::deadline_too_tight, "over-budget measured timing was accepted");
  // 48 kHz/128 has five callbacks to cover 5 us + 20% and 12 ns of handoff.
  // A 1,204 ns ceiling leaves no integer strictly above the 1,203 ns floor.
  bad = approval;
  auto& gap = bad.timings[3].single.shortest_outer_gap_ns;
  gap = 1'204;
  require(selectMeasuredTiming(&bad, "record", "digest", "lite", 48'000, 128).reason ==
              Reason::deadline_too_tight, "an empty strict window was accepted");
  ++gap;
  const auto narrow = selectMeasuredTiming(&bad, "record", "digest", "lite", 48'000, 128);
  require(narrow && narrow.timing.steady_callback_gap_ns == 1'204,
          "the only gap inside a strict measured window was lost");
}

std::uint64_t floorCallbackGap(const CellExpectation& cell) {
  return static_cast<std::uint64_t>(cell.host_frames) * cell.callbacks_per_gap *
         1'000'000'000ULL / cell.rate;
}

// Exercise both host setup layouts without requiring any provider headers.
struct EarlierSetup {
  std::uint32_t host_sample_rate{}, host_block_size{};
  std::uint64_t min_callback_gap_ns{};
  std::uint32_t max_blocks_per_callback{};
};
struct SteadySetup : EarlierSetup {
  std::uint64_t steady_callback_gap_ns{};
};

void checkSetup(const CellExpectation& cell, const t3k::a2::PreparedCallbackTiming& prepared) {
  EarlierSetup earlier;
  SteadySetup steady;
  struct ReadOnlySetup : EarlierSetup {
    const std::uint64_t steady_callback_gap_ns = 0;
  } readOnly;
  require(!prepared.applyTo(earlier) && !prepared.applyTo(readOnly) && prepared.applyTo(steady),
          "measured setup must require a writable steady gap");
  const auto period = 1'000'000'000ULL * cell.host_frames / cell.rate;
  require(prepared.steady_callback_gap_ns == period && steady.steady_callback_gap_ns == period,
          "steady gap must be one floored host period");
  for (const EarlierSetup* setup : {&earlier, static_cast<EarlierSetup*>(&steady)})
    require(setup->host_sample_rate == cell.rate && setup->host_block_size == cell.host_frames &&
                setup->min_callback_gap_ns == floorCallbackGap(cell) &&
                setup->max_blocks_per_callback == cell.maximum_blocks,
            "provider setup changed the submitting callback bound");
}

std::uint32_t modelFramesForCallback(t3k::ChainRate& converter,
                                     const CellExpectation& cell) {
  if (!t3k::ChainRate::needsConversion(cell.rate)) return cell.host_frames;

  std::uint32_t model_frames = 0;
  converter.process(cell.host_frames,
      [](std::size_t) { return 0.0f; },
      [&](const float* input, float* left, float* right, std::size_t count) {
        model_frames += static_cast<std::uint32_t>(count);
        std::copy_n(input, count, left);
        std::copy_n(input, count, right);
      },
      [](std::size_t, float, float) {});
  return model_frames;
}

void checkRejectedInputs() {
  require(!t3k::a2::prepareCallbackTiming(0, 32), "offline rate was accepted");
  require(!t3k::a2::prepareCallbackTiming(44'100, 0), "offline buffer was accepted");
  require(!t3k::a2::prepareCallbackTiming(48'000, 256), "unknown buffer was accepted");
  require(!t3k::a2::prepareCallbackTiming(88'200, 128), "unknown rate was accepted");

  require(!t3k::a2::prepareCallbackTiming(48000.5, 64), "fractional host rate was rounded");
  require(!t3k::a2::prepareCallbackTiming(48000, 64, 44100), "different model rate was accepted");
  const auto prepared = t3k::a2::prepareCallbackTiming(48'000, 32);
  require(!prepared.beginCallback(0, 96, 32, 32).valid(),
          "unknown callback start was accepted");
  require(!prepared.beginCallback(100, 96, 32, 31).valid(),
          "changed host buffer was accepted");
  require(!prepared.beginCallback(100, 95, 33, 32).valid(),
          "too many model frames were accepted");
  SteadySetup unsupported;
  unsupported.steady_callback_gap_ns = 1;
  t3k::a2::prepareCallbackTiming(44100, 127).applyTo(unsupported);
  require(!unsupported.steady_callback_gap_ns, "unsupported cell made a steady promise");
}

void checkMeasuredBounds(const CellExpectation& cell) {
  using namespace t3k::a2;
  const auto period = 1'000'000'000ULL * cell.host_frames / cell.rate;
  const auto high = period * 9 / 10;
  const auto untilDue = std::uint64_t{a2LeadBlocks} * 128 * cell.rate / (48000 * cell.host_frames);
  constexpr std::uint64_t worstUs = 1500, workerAllowance = 700000;
  const auto required = worstUs * 1200 + workerAllowance;
  const auto measured = [&](MeasuredTiming evidence) {
    return measuredCallbackTiming(cell.rate, cell.host_frames, 48000, a2LeadBlocks, evidence);
  };
  const auto timing = measured({worstUs, workerAllowance, high});
  const auto steady = timing.steady_callback_gap_ns;
  require(timing && steady < high && untilDue * steady > required &&
              timing.min_callback_gap_ns == steady * cell.callbacks_per_gap,
          "measured timing did not leave headroom on both sides");
  require(!measured({}) && !measured({worstUs, workerAllowance, 0}) &&
              !measured({worstUs, 0, high}) && !measured({0, workerAllowance, high}) &&
              !measured({UINT64_MAX, workerAllowance, high}) &&
              !measured({worstUs, UINT64_MAX, high}) &&
              !measured({worstUs, workerAllowance, required / untilDue}) &&
              !measuredCallbackTiming(cell.rate, cell.host_frames, 48000, 2, {worstUs, workerAllowance, high}),
          "an unmeasured, impossible or overflowing window was accepted");
  const auto clipped = measured({worstUs, workerAllowance, UINT64_MAX});
  require(clipped && clipped.steady_callback_gap_ns < period,
          "an unusually long observed gap overstated the host period");

  // Exact lower bound and alternating late/early arrivals are permitted.
  // An early call must stop even when no quantum is submitted in it.
  CallbackSchedule schedule(timing);
  t3k::ChainRate chain;
  chain.prepare(cell.rate, cell.host_frames);
  std::uint64_t stamp = 10;
  unsigned pending = 0;
  for (unsigned i = 0; i < 512; ++i) {
    const auto count = modelFramesForCallback(chain, cell);
    require(schedule.beginCallback(stamp, cell.host_frames, true), "ordinary measured jitter stopped the clock");
    const auto block = schedule.slice(pending, count, count).next();
    require(!schedule.stopped() && block.valid == (pending + count >= model_quantum_frames),
            "steady jitter changed a dispatch");
    if (block.valid)
      require(block.min_callback_gap_ns == timing.min_callback_gap_ns,
              "submitted gap exceeded its preparation");
    pending = (pending + count) % model_quantum_frames;
    if (i < 511) stamp += (i % 2) ? steady : (2 * period - steady);
  }
  require(!schedule.beginCallback(stamp + steady - 1, cell.host_frames, true) &&
              schedule.stopped() && schedule.earlyCallback().observed_ns == steady - 1 &&
              schedule.earlyCallback().required_ns == steady,
          "missed the first short gap or lost its evidence");
}

// Callback 12 can start with 124 converted frames carried over. A single
// 132-frame slice then closes two blocks. A boundary between them must not
// change either deadline or leak one timing into the trailing seven frames.
void checkMixedSlices() {
  using namespace t3k::a2;
  const auto run = [](std::initializer_list<unsigned> partitions) {
    CallbackSchedule clock(prepareCallbackTiming(44100, 128));
    unsigned accumulated = 0;
    for (unsigned i = 1; i <= 11; ++i) {
      const auto end = i * 128u * 48000u / 44100u;
      require(clock.beginCallback(i * 128'000'000'000ULL / 44100, 128, true),
              "lost a mixed-slice setup callback");
      clock.slice(accumulated % 128, end - accumulated, end - accumulated);
      accumulated = end;
    }
    const auto start = 12 * 128'000'000'000ULL / 44100;
    require(accumulated % 128 == 124 && clock.beginCallback(start, 128, true),
            "wrong mixed-slice starting phase");
    unsigned remaining = 139, seen = 0;
    for (const auto count : partitions) {
      const auto expected = (accumulated % 128 + count) / 128;
      auto timings = clock.slice(accumulated % 128, count, remaining);
      require(!clock.stopped(), "valid mixed slice stopped");
      unsigned got = 0;
      const auto consume = [&](CallbackTiming timing) {
        require(timing.valid && seen < 2 && timing.blocks_after == 1 - seen &&
                    timing.callback_start_ns == start && timing.max_blocks_per_callback == 2 &&
                    timing.min_callback_gap_ns == 128'000'000'000ULL / 44100,
                "mixed-slice countdown changed");
        ++got;
        ++seen;
      };
      while (timings.valid()) consume(timings.next());
      require(got == expected, "mixed slice lost or borrowed a block timing");
      remaining -= count;
      accumulated += count;
    }
    require(!remaining && seen == 2, "mixed-slice stream lost a dispatch");
  };
  run({4, 128, 7});
  run({132, 7});
  run({139});
  run({3, 129, 7});
  run({4, 127, 8});
}

void checkScheduleStops() {
  using namespace t3k::a2;
  const auto cell = prepareCallbackTiming(48000, 32);
  for (const auto frames : {0u, 16u, 31u, 32u, 33u, 128u}) {
    CallbackSchedule clock(cell);
    require(clock.beginCallback(100, 32, true) && !clock.slice(0, 32, 32).valid(),
            "partial first quantum should have no timing");
    require(!clock.beginCallback(1'000'100, frames, frames != 32) &&
                !clock.beginCallback(2'000'100, 32, true) && clock.stopped(),
            "offline or irregular callback did not permanently stop before a block was due");
  }
  for (const auto stamp : {0u, 99u, 100u}) {
    CallbackSchedule clock(cell);
    require(clock.beginCallback(100, 32, true) && !clock.beginCallback(stamp, 32, true),
            "absent, backward or duplicate outer timestamp accepted");
  }
  // Reproduces a strictly increasing but impossible 44.1 kHz timeline.
  CallbackSchedule early(prepareCallbackTiming(44100, 128));
  require(early.beginCallback(100, 128, true) && early.slice(0, 139, 139).valid(),
          "control did not dispatch the first block");
  require(!early.beginCallback(101, 128, true) && early.stopped() &&
              !early.slice(11, 140, 140).valid() && !early.beginCallback(10'000'000, 128, true),
          "one-nanosecond host gap was allowed to keep the steady promise");

  CallbackSchedule empty(cell);
  require(empty.beginCallback(100, 32, true) && !empty.slice(0, 32, 32).valid() &&
              !empty.beginCallback(99 + cell.steady_callback_gap_ns, 32, true) && empty.stopped(),
          "an early callback without a complete quantum escaped the wall-clock bound");

  CallbackSchedule split(cell);
  require(split.beginCallback(100, 32, true) && !split.slice(0, 8, 32).valid() &&
              !split.slice(8, 8, 32).valid() && split.stopped(),
          "a split restarted the outer count before a block was due");
  CallbackSchedule missing(cell);
  require(missing.beginCallback(100, 32, true) && !missing.slice(0, 8, 32).valid() &&
              !missing.beginCallback(1'000'100, 32, true),
          "a new callback discarded an unfinished slice");
  CallbackSchedule interrupted(cell);
  require(interrupted.beginCallback(100, 32, true) && !interrupted.slice(0, 32, 32).valid() &&
              interrupted.beginCallback(1'000'100, 32, true) && !interrupted.slice(32, 16, 16).valid() &&
              interrupted.stopped(), "a retained stage ignored a partial upstream interruption");
  CallbackSchedule resetInPlace(cell);
  require(resetInPlace.beginCallback(100, 32, true) && !resetInPlace.slice(0, 32, 32).valid() &&
              resetInPlace.beginCallback(1'000'100, 32, true) && !resetInPlace.slice(0, 32, 32).valid() &&
              resetInPlace.stopped(), "a pending quantum vanished without a new preparation");
  CallbackSchedule gap(cell);
  require(gap.beginCallback(100, 32, true) && !gap.slice(0, 32, 32).valid() &&
              gap.beginCallback(1'000'100, 32, true) && !gap.beginCallback(2'000'100, 32, true),
          "a live stage restarted after a missing render");

  // Both lengths are individually legal. Repeating either eventually
  // requires a phase change, even though no callback exceeds two quanta.
  for (const auto frames : {139u, 140u}) {
    CallbackSchedule drift(prepareCallbackTiming(44100, 128));
    const auto firstImpossible = frames == 139 ? 23u : 32u;
    for (unsigned i = 1; i <= firstImpossible; ++i) {
      require(drift.beginCallback(i * 128'000'000'000ULL / 44100, 128, true),
              "premature drift refusal");
      const auto pending = (i - 1) * frames % model_quantum_frames;
      const auto block = drift.slice(pending, 128, frames).next();
      if (i == firstImpossible) {
        require(!block.valid && drift.stopped(), "impossible phase received a deadline");
      } else {
        require(block.valid, "possible phase lost its first block");
        drift.slice(pending, frames - 128, frames - 128);
        require(!drift.stopped(), "possible phase was stopped mid-callback");
      }
    }
  }
}

// A promoted reserve keeps its converter phase. At 48 kHz / 64 frames the
// first callback can therefore arrive with half a model quantum already
// pending. This is the audio-thread observation after the control-thread
// reserve handoff, without resetting the live delay state.
void checkInheritedPendingHandoff() {
  using namespace t3k::a2;
  const auto prepared = prepareCallbackTiming(48000, 64);
  CallbackSchedule clock(prepared);
  constexpr std::uint64_t first = 1'000'000'000ULL;

  CallbackSchedule fresh(prepared);
  require(fresh.beginCallback(first, 64, true) && !fresh.slice(64, 64, 64).valid() && fresh.stopped(),
          "ordinary preparation adopted a spurious inherited phase");
  for (const auto pending : {std::size_t{128}, std::size_t{129}, std::size_t(-1)}) {
    CallbackSchedule malformed(prepared);
    require(malformed.beginCallback(first, 64, true) &&
                !malformed.slice(pending, 64, 64, true).valid() && malformed.stopped(),
            "inherited a whole or overflowing quantum");
  }
  require(clock.beginCallback(first, 64, true), "inherited-phase callback was rejected");
  const auto firstBlock = clock.slice(64, 64, 64, true).next();
  require(!clock.stopped() && firstBlock.valid &&
              firstBlock.callback_start_ns == first && firstBlock.blocks_after == 0 &&
              firstBlock.min_callback_gap_ns == prepared.min_callback_gap_ns,
          "inherited pending phase lost its callback timing");

  require(clock.beginCallback(first + prepared.steady_callback_gap_ns, 64, true),
          "steady callback after inherited phase was rejected");
  require(!clock.slice(0, 64, 64).valid() && !clock.stopped(),
          "inherited phase did not advance to the next callback");

  require(clock.beginCallback(first + 2 * prepared.steady_callback_gap_ns, 64, true),
          "callback before pending mismatch was rejected");
  require(!clock.slice(1, 64, 64, true).valid() && clock.stopped(),
          "subsequent pending mismatch was accepted after handoff");
}

// One retained converter can feed up to 15 preceding delayed stages. A1
// contributes three quanta. A2 contributes its measured lead plus the adapter
// quantum, six in the current setup. Replay every actual A1/A2 mixture against
// the converter's output, including 768 frames at 44.1 kHz / 32 and 64.
void checkSerialStarts(const CellExpectation& cell, const std::vector<unsigned>& train,
                       unsigned period) {
  using namespace t3k::a2;
  constexpr unsigned maxStages = 15;
  constexpr unsigned a1DelayBlocks = 3;
  constexpr unsigned adapterDelayBlocks = 1;
  constexpr unsigned a2DelayBlocks = a2LeadBlocks + adapterDelayBlocks;
  static_assert(a2DelayBlocks == 6, "the serial sweep must derive the current six-block A2 delay");
  for (unsigned a2Stages = 0; a2Stages <= maxStages; ++a2Stages) {
    for (unsigned a1Stages = 0; a1Stages + a2Stages <= maxStages; ++a1Stages) {
      const auto delays = a2Stages * a2DelayBlocks + a1Stages * a1DelayBlocks;
      if (!delays) continue;
      CallbackSchedule clock(prepareCallbackTiming(cell.rate, cell.host_frames));
      unsigned pending = 0, trim = delays * model_quantum_frames;
      unsigned dispatches = 0;
      for (std::size_t i = 0; i < train.size() && dispatches < a2DelayBlocks * period; ++i) {
        const auto stamp = 1 + i * 1'000'000'000ULL * cell.host_frames / cell.rate;
        require(clock.beginCallback(stamp, cell.host_frames, true), "regular startup callback rejected");
        const auto skip = std::min(trim, train[i]);
        trim -= skip;
        const auto count = train[i] - skip;
        if (!count) continue;
        const auto blocks = (pending + count) / model_quantum_frames;
        const auto timing = clock.slice(pending, count, count).next();
        if (clock.stopped() || timing.valid != (blocks != 0) ||
            (blocks && timing.blocks_after != blocks - 1)) {
          std::cerr << cell.rate << '/' << cell.host_frames << " upstream_quanta=" << delays
                    << " a1_stages=" << a1Stages << " a2_stages=" << a2Stages
                    << " callback=" << i + 1 << " frames=" << count << " pending=" << pending << '\n';
          throw std::runtime_error("serial startup incorrectly stopped delivery");
        }
        pending = (pending + count) % model_quantum_frames;
        dispatches += blocks;
      }
      require(!trim && dispatches >= a2DelayBlocks * period, "startup train ended before the phase check");
    }
  }
}

// Replace a node at every converter phase, with no carried model quantum.
// Feed one sample per slice so the only legal dispatch is the last sample.
void checkResetPhases(const CellExpectation& cell, const std::vector<unsigned>& train,
                      unsigned period) {
  using namespace t3k::a2;
  const auto prepared = prepareCallbackTiming(cell.rate, cell.host_frames);
  for (std::size_t reset = 0; reset < period + 2; ++reset) {
    CallbackSchedule clock(prepared);
    unsigned pending = 0;
    std::uint64_t lastDispatch = 0;
    for (auto i = reset; i < reset + period; ++i) {
      const auto stamp = 1 + i * 1'000'000'000ULL * cell.host_frames / cell.rate;
      require(clock.beginCallback(stamp, cell.host_frames, true), "fresh clock rejected callback");
      for (auto left = train[i]; left; --left) {
        const auto block = clock.slice(pending, 1, left).next();
        pending = (pending + 1) % model_quantum_frames;
        require(!clock.stopped() && block.valid == (pending == 0),
                "node reset shifted a last-sample boundary");
        if (block.valid) {
          require(block.callback_start_ns == stamp && block.blocks_after == (left - 1) / model_quantum_frames &&
                      block.min_callback_gap_ns == floorCallbackGap(cell) &&
                      block.max_blocks_per_callback == cell.maximum_blocks,
                  "outer timing changed across single-sample slices");
          require(!lastDispatch || lastDispatch == stamp ||
                      stamp - lastDispatch >= block.min_callback_gap_ns,
                  "reset shortened the minimum dispatch gap");
          lastDispatch = stamp;
        }
      }
    }
  }
}

void checkMisalignments(const CellExpectation& cell, std::uint32_t model_frames) {
  const auto prepared = t3k::a2::prepareCallbackTiming(cell.rate, cell.host_frames);
  for (std::uint32_t offset = 0; offset < t3k::a2::model_quantum_frames; ++offset) {
    const auto expected = (offset + model_frames) / t3k::a2::model_quantum_frames;
    auto cursor = prepared.beginCallback(9'000, offset, model_frames, cell.host_frames);
    require(cursor.valid() == (expected != 0 && expected <= cell.maximum_blocks),
            "misaligned callback validity changed");
    for (std::uint32_t block = 0; block < expected; ++block) {
      const auto timing = cursor.next();
      require(timing.valid && timing.blocks_after == expected - block - 1,
              "misaligned blocks_after was wrong");
      require(timing.callback_start_ns == 9'000 &&
                  timing.min_callback_gap_ns == floorCallbackGap(cell) &&
                  timing.max_blocks_per_callback == cell.maximum_blocks,
              "misaligned timing fields changed");
    }
    require(!cursor.next().valid, "misaligned cursor returned an extra block");
  }
}

void checkCell(const CellExpectation& cell) {
  const auto prepared = t3k::a2::prepareCallbackTiming(cell.rate, cell.host_frames);
  require(prepared.valid && prepared.host_sample_rate == cell.rate &&
              prepared.host_block_frames == cell.host_frames,
          "prepared timing cell is missing");
  require(prepared.min_callback_gap_ns == floorCallbackGap(cell) &&
              prepared.max_blocks_per_callback == cell.maximum_blocks &&
              prepared.maximum_model_frames == (cell.host_frames * 48000u + cell.rate - 1) / cell.rate,
          "prepared timing cell has the wrong gap, block count or model-frame bound");
  checkSetup(cell, prepared);

  t3k::ChainRate converter;
  converter.prepare(cell.rate, static_cast<int>(cell.host_frames));
  const auto quantum = cell.rate * t3k::a2::model_quantum_frames;
  const auto period = quantum / std::gcd(quantum, cell.host_frames * 48000u);
  std::vector<unsigned> train;
  t3k::a2::CallbackSchedule clock(prepared);
  std::uint64_t accumulated_model_frames = 0;
  std::uint32_t observed_maximum = 0;
  std::uint32_t first_block_callback = 0;
  bool saw_block = false;
  std::uint32_t last = 0, shortest = UINT32_MAX;
  std::uint32_t multiple = 0;
  // This covers the resampler's startup phase and a long sequence of callback
  // boundaries. The converter remains continuous across every host callback.
  for (std::uint32_t callback = 0; callback < 32768; ++callback) {
    const auto current_model_frames = modelFramesForCallback(converter, cell);
    if (callback < 8192) train.push_back(current_model_frames);
    require(current_model_frames <= prepared.maximum_model_frames,
            "conversion exceeded the callback bound");
    const auto start_ns = 1000000000ULL + static_cast<std::uint64_t>(callback) * cell.host_frames *
                          1'000'000'000ULL / cell.rate;
    const auto expected = static_cast<std::uint32_t>(
        (accumulated_model_frames % t3k::a2::model_quantum_frames +
         current_model_frames) /
        t3k::a2::model_quantum_frames);
    auto cursor = prepared.beginCallback(start_ns, accumulated_model_frames,
                                         current_model_frames, cell.host_frames);
    require(clock.beginCallback(start_ns, cell.host_frames, true), "steady outer callback stopped");
    auto slice = clock.slice(accumulated_model_frames % t3k::a2::model_quantum_frames,
                             current_model_frames, current_model_frames);
    require(!clock.stopped() && slice.valid() == (expected != 0),
            "real converter violated the steady block clock");
    require(cursor.valid() == (expected != 0), "callback block count was rejected");
    if (expected != 0) {
      if (!saw_block) {
        first_block_callback = callback;
        saw_block = true;
      }
      else shortest = std::min(shortest, callback - last);
      last = callback;
      multiple += (expected == 2);
      observed_maximum = std::max(observed_maximum, expected);
    }
    for (std::uint32_t block = 0; block < expected; ++block) {
      const auto timing = cursor.next();
      const auto actual = slice.next();
      require(actual.valid && actual.callback_start_ns == timing.callback_start_ns &&
                  actual.min_callback_gap_ns == timing.min_callback_gap_ns &&
                  actual.max_blocks_per_callback == timing.max_blocks_per_callback &&
                  actual.blocks_after == timing.blocks_after,
              "steady clock omitted or changed a dispatch");
      require(timing.valid && timing.callback_start_ns == start_ns &&
                  timing.min_callback_gap_ns == prepared.min_callback_gap_ns &&
                  timing.max_blocks_per_callback == prepared.max_blocks_per_callback &&
                  timing.blocks_after == expected - block - 1,
              "callback timing cursor returned the wrong block metadata");
    }
    require(!cursor.valid() && !cursor.next().valid, "callback timing cursor returned too many blocks");
    require(!slice.valid() && !slice.next().valid, "slice returned an extra dispatch");
    accumulated_model_frames += current_model_frames;
  }

  // Keep the receipt self-describing. `shortest` is a callback-count gap,
  // while `observed_maximum` is a block count. The old minimum/maximum labels
  // made those unrelated units look like one range and produced misleading
  // rows such as `minimum=3 maximum=1`.
  const std::string summary =
      " first=" + std::to_string(first_block_callback) +
      " shortest_gap_callbacks=" + std::to_string(shortest) +
      " max_blocks_per_callback=" + std::to_string(observed_maximum) +
      " double=" + std::to_string(multiple) +
      " frames=" + std::to_string(accumulated_model_frames);
  require(summary.find("shortest_gap_callbacks=") != std::string::npos &&
              summary.find("max_blocks_per_callback=") != std::string::npos &&
              summary.find(" minimum=") == std::string::npos &&
              summary.find(" maximum=") == std::string::npos,
          "callback timing summary labels have ambiguous units");
  std::cout << cell.rate << '/' << cell.host_frames << " gap_ns=" << prepared.min_callback_gap_ns
            << " steady_ns=" << prepared.steady_callback_gap_ns << summary << std::endl;
  require(shortest == cell.callbacks_per_gap, "wrong measured minimum callbacks between emitted blocks");
  require(saw_block && first_block_callback == cell.first_block_callback,
          "first model block arrived at the wrong callback");
  require(observed_maximum == cell.maximum_blocks,
          "long callback train found the wrong maximum block count");
  checkMisalignments(cell, prepared.maximum_model_frames);
  if (cell.rate == 44100) checkMisalignments(cell, prepared.maximum_model_frames - 1);
  checkResetPhases(cell, train, period);
  checkSerialStarts(cell, train, period);
}

} // namespace

int main() try {
  checkWindowStateInterleavings();
  checkCallbackWindows();
  checkCallbackHandoff();
  std::cout << "A2 callback window storage passed for four independent lanes at all nine shapes\n";
  checkRejectedInputs();
  checkMeasuredTimingSelector();
  checkTimingApprovalIdentity();
  checkPriorFailures();
  checkFailedCellDependencies();
  checkWorkerExclusions();
  checkFailedObservationBounds();
  checkTimingEvidence();
  checkScheduleStops();
  checkInheritedPendingHandoff();
  checkMixedSlices();
  for (const auto& cell : expected_cells) {
    checkMeasuredBounds(cell);
    checkCell(cell);
  }
  std::cout << "A2 callback timing passed for 9 cells, serial starts, resets, mixed double dispatches, drift, measured jitter and long trains\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
