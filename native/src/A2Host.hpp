#pragma once

#include "A2ApprovalIdentity.hpp"
#include "A2CallbackTiming.hpp"
#include "A2GpuStatus.hpp"
#include "A2TimingSelection.hpp"
#include "A2Worker.hpp"
#include "GpuNam.hpp"
#include "NamTiers.hpp"
#if T3K_HAS_A2_PROVIDER_API
#include "A2CalibrationResources.hpp"
#include "A2GpuLease.hpp"
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
#include "A2PreviewRecords.hpp"
#endif
#if defined(T3K_HAS_A2_CALIBRATION_APPROVALS) && T3K_HAS_A2_CALIBRATION_APPROVALS
#include "A2CalibrationApprovals.hpp"
#endif
#if defined(T3K_HAS_A2_MEASURED_TIMING_APPROVALS) && T3K_HAS_A2_MEASURED_TIMING_APPROVALS
#ifndef T3K_A2_MEASURED_TIMING_HEADER
#error "A2 measured timing requires the absolute path to its audited table"
#endif
#include T3K_A2_MEASURED_TIMING_HEADER
#endif
#endif

#include <atomic>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace t3k::a2 {

// One process, up to four independent streams. The node and transport can
// both use eight slots of storage. Only three model blocks may be in flight.
// The lead must leave those three free in the ring, so eight slots allow five.
inline constexpr A2RuntimeConfig providerConfig{.lead = a2LeadBlocks, .slots = 3, .maxInflight = 3, .ring = 8};
static_assert(providerConfig.valid());

#if T3K_HAS_A2_PROVIDER_API
static_assert(A2GpuLease::capacity == a2TimingLaneCapacity);

inline std::string_view approvedDigest(std::string_view recordId) noexcept {
#if defined(T3K_HAS_A2_CALIBRATION_APPROVALS) && T3K_HAS_A2_CALIBRATION_APPROVALS
  for (const auto& approval : a2CalibrationApprovals)
    if (approval.recordId == recordId) return approval.sha256;
#else
  (void)recordId;
#endif
  return {};
}

inline constexpr std::span<const MeasuredTimingApproval> measuredTimingApprovals() noexcept {
#if defined(T3K_HAS_A2_MEASURED_TIMING_APPROVALS) && T3K_HAS_A2_MEASURED_TIMING_APPROVALS
  return a2MeasuredTimingApprovals;
#else
  return {};
#endif
}

inline std::string_view previewDigest(std::string_view recordId) noexcept {
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
  for (const auto& record : a2PreviewRecords)
    if (record.recordId == recordId) return record.sha256;
#else
  (void)recordId;
#endif
  return {};
}

constexpr bool mayReadPreviewRecord(bool explicitOptIn, bool hasModelBytes) noexcept {
  // A model-free probe cannot create a provider. Model bytes require consent.
  return explicitOptIn || !hasModelBytes;
}
#endif

struct StageStatus {
  std::optional<SelectedTier> tier;
  std::string_view reason;
  A2GpuExplanation explanation;
  bool previewMeasured = false; // Real record; not a qualified timing approval.
  bool eligible = false;
  bool providerActive = false;
  EarlyCallback earlyCallback{};
  A2WorkerMode worker = A2WorkerMode::none; // Kept after a stop.

  void noteScheduleStop(EarlyCallback gap) noexcept {
    providerActive = eligible = false;
    earlyCallback = gap;
    if (gap.required_ns) reason = "early_callback";
    else if (reason.empty()) reason = "delivery_stopped";
    explanation = explainA2Gpu(reason);
  }
};

// One admission object per stream. The caller owns the GPU node and destroys
// it before releasing this object. Never call prepare from the audio thread.
class Host {
public:
  Host() = default;
  // As with preparation, move only while the stage is quiescent. Transfer
  // the stop together with its schedule and leave the source unprepared.
  Host(Host&& other) noexcept { *this = std::move(other); }
  Host& operator=(Host&& other) noexcept {
    if (this == &other) return *this;
    status_ = std::exchange(other.status_, {});
    schedule_ = std::exchange(other.schedule_, {});
    stop_.store(other.stop_.exchange(0, std::memory_order_relaxed), std::memory_order_relaxed);
#if T3K_HAS_A2_PROVIDER_API
    admissionId_ = std::exchange(other.admissionId_, {});
    lease_ = std::move(other.lease_);
#endif
    return *this;
  }

  void clear() noexcept {
    status_ = {};
    schedule_ = {};
    stop_.store(0, std::memory_order_relaxed);
#if T3K_HAS_A2_PROVIDER_API
    admissionId_.clear();
    lease_ = {};
#endif
  }

  void select(std::optional<SelectedTier> tier) noexcept {
    status_.tier = tier;
#if !T3K_HAS_A2_PROVIDER_API && !(defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF)
    status_.reason = "sdk_unavailable";
    status_.explanation = explainA2Gpu(status_.reason);
#endif
  }
  // Preparation owns the lease until teardown, even after the audio writer
  // stops delivery. Only status() projects current provider activity.
  bool admitted() const noexcept { return status_.providerActive; }
  std::string_view preparationReason() const noexcept { return status_.reason; }

  std::unique_ptr<GpuNam> refuse(std::string_view reason) noexcept {
    status_.reason = reason;
    status_.explanation = explainA2Gpu(reason);
    status_.eligible = false;
    return {};
  }

  StageStatus status(const GpuNam* gpu) const noexcept {
    auto result = status_;
#if T3K_HAS_A2_PROVIDER_API
    if (gpu) result.worker = gpu->a2WorkerMode();
    if (result.providerActive && gpu) {
      const auto actual = gpu->a2Status();
      if (!GpuNam::a2Running(actual)) {
        result.providerActive = result.eligible = false;
        result.reason = actual.refusal == pulp::gpu_audio::GpuA2Refusal::None
            ? "delivery_stopped" : pulp::gpu_audio::gpu_a2_refusal_name(actual.refusal);
        result.explanation = explainA2Gpu(result.reason);
      }
    }
#elif defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
    if (result.providerActive && gpu && !gpu->a2DeliveryActiveForTest()) {
      result.providerActive = result.eligible = false;
      result.reason = "delivery_stopped";
      result.explanation = explainA2Gpu(result.reason);
    }
#else
    (void)gpu;
#endif
    // A transport snapshot can still report GPU delivery or only a generic
    // stop. Read the audio writer's entire decision once, never its schedule.
    const auto stop = stop_.load(std::memory_order_acquire);
    if (stop)
      result.noteScheduleStop(stop == stoppedWithoutGap ? EarlyCallback{} :
          EarlyCallback{static_cast<std::uint32_t>(stop), static_cast<std::uint32_t>(stop >> 32)});
    return result;
  }

#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
  // Only the standalone handoff test provides this definition.
  std::unique_ptr<GpuNam> prepare(double, int, float, nam::DSP&, std::span<const uint8_t>,
                                  A2RuntimeConfig, NamShadowObserver*, bool);
#elif T3K_HAS_A2_PROVIDER_API
  std::string_view admissionId() const noexcept { return admissionId_; }

  std::unique_ptr<GpuNam> prepare(double rate, int frames, float modelSize, nam::DSP& cpu,
                                  std::span<const uint8_t> requestedModel,
                                  A2RuntimeConfig runtime, NamShadowObserver* observer,
                                  bool explicitPreviewOptIn = false) {
    using namespace pulp::gpu_audio;
    // Standalone prepare may follow a stopped schedule. Preserve only
    // the selected tier, never a lease, refusal or stop from the old node.
    const auto selectedTier = status_.tier;
    clear();
    select(selectedTier);
    if (!status_.tier) return refuse("wrong_model_or_slots");
    const auto prepared = prepareCallbackTiming(rate, frames, cpu.GetExpectedSampleRate());
    schedule_ = CallbackSchedule(prepared);
    if (!prepared) return refuse("host_cell_not_measured");
    const auto kind = status_.tier->kind == A2Model::Kind::Lite ? A2CalibrationKind::Lite
                                                               : A2CalibrationKind::Full;
    if (!runtime.valid()) return refuse("wrong_model_or_slots");
    auto id = currentA2RecordId(kind);
    if (const auto held = priorFailure(id); held != TimingSelectionReason::selected)
      return refuse(timingSelectionReasonName(held));
    const auto approved = approvedDigest(id);
    // A record may inform a passive, model-free availability probe while the
    // toggle is off. Only the explicit request can reach provider creation.
    const auto preview = mayReadPreviewRecord(explicitPreviewOptIn, !requestedModel.empty())
        ? previewDigest(id) : std::string_view{};
    const auto expectedDigest = !approved.empty() ? approved : preview;
    if (id.empty() || expectedDigest.empty()) {
      const bool liteMeasuredHere = mayReadPreviewRecord(explicitPreviewOptIn, !requestedModel.empty()) &&
          kind == A2CalibrationKind::Full &&
          !previewDigest(currentA2RecordId(A2CalibrationKind::Lite)).empty();
      return refuse(liteMeasuredHere ? "preview_full_not_measured" : "no_record");
    }
    const auto record = loadA2CalibrationResource(kind);
    if (record.status == A2CalibrationResourceStatus::Absent) return refuse("no_record");
    if (record.status != A2CalibrationResourceStatus::Loaded || record.recordId != id ||
        pulp::runtime::sha256_hex(reinterpret_cast<const std::uint8_t*>(record.bytes.data()),
                                  record.bytes.size()) != expectedDigest)
      return refuse("unreadable_record");
    const auto calibration = read_gpu_a2_calibration(record.bytes);
    if (calibration.refusal != GpuA2Refusal::None)
      return refuse(gpu_a2_refusal_name(calibration.refusal));
    if (!calibration.calibration) return refuse("unreadable_record");
    // Both CPU opt-in and GPU preparation require the same approved bytes,
    // tier kind and measured schedule. No model bytes are needed for selection.
    GpuA2HostSetup setup{};
    PreparedCallbackTiming timing{};
    if (!approved.empty()) {
      const std::string_view tierId = kind == A2CalibrationKind::Lite ? "lite" : "full";
      const auto selected = selectApprovedTiming(measuredTimingApprovals(), id, approved, tierId,
                                                 rate, prepared.host_block_frames, runtime.lead);
      if (!selected) return refuse(timingSelectionReasonName(selected.reason));
      timing = selected.timing;
    } else {
      // Preview uses only a real SDK record. Reserve 25% of both nominal host
      // callback gaps for scheduler jitter; the SDK adds its own 20% GPU
      // service reserve and decides each exact cell at the selected lead.
      timing = prepared;
      timing.steady_callback_gap_ns = timing.steady_callback_gap_ns * 3 / 4;
      timing.min_callback_gap_ns = timing.min_callback_gap_ns * 3 / 4;
      status_.previewMeasured = true;
    }
    if (!timing.applyTo(setup)) return refuse("no_callback_timing");
    setup.instances = A2GpuLease::capacity;
    schedule_ = CallbackSchedule(timing);
    if (requestedModel.empty()) {
      // The provider alone decides admission after opt-in.
      status_.eligible = true;
      return {};
    }
    auto lease = A2GpuLease::acquire();
    if (!lease) {
      if (lease.reason() == A2GpuLeaseReason::other_process) return refuse("other_process");
      if (lease.reason() == A2GpuLeaseReason::capacity_full) return refuse("stream_capacity");
      return refuse("stream_count_unavailable");
    }
    GpuA2Refusal refusal = GpuA2Refusal::NotPrepared;
    std::string_view problem;
    auto node = GpuNam::createA2(requestedModel, modelSize, cpu, setup, calibration,
                                 runtime, problem, refusal, observer);
    if (!node) return refuse(status_.previewMeasured && runtime.lead < a2LeadBlocks &&
                             (refusal == GpuA2Refusal::DeadlineTooTight ||
                              refusal == GpuA2Refusal::FailedCell)
                             ? "preview_delay_unavailable" : gpu_a2_refusal_name(refusal));
    // Retain exactly the identifier whose bytes passed the approval check.
    admissionId_ = std::move(id);
    lease_ = std::move(lease);
    status_.eligible = status_.providerActive = true;
    return node;
  }
#endif

  // Only the audio thread writes the time stamp. All stages in the rig share
  // the outer callback's stamp even if the converter splits an input block.
  void beginCallback(GpuNam& gpu, std::uint64_t start, std::size_t frames, bool realtime,
                     bool currentObservation = true) noexcept {
    // A stale observation can stop delivery during live playback. Only
    // an offline host may wait for the worker, even after delivery stops.
    gpu.setOffline(!realtime);
    if (!schedule_.stopped() && !schedule_.beginCallback(start, frames, realtime && currentObservation))
      stopDelivery(gpu);
  }

  NamBlockTiming timing(GpuNam& gpu, std::size_t count, std::size_t remaining) noexcept {
#if T3K_HAS_A2_PROVIDER_API || (defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF)
    if (schedule_.stopped()) return {};
    // GpuNam consumes the first timing and decrements blocks_after for
    // each additional quantum completed in the same processBlock call.
    const auto block = schedule_.slice(gpu.pendingFrames(), count, remaining, gpu.continuingReserve()).next();
    if (schedule_.stopped()) stopDelivery(gpu);
#if T3K_HAS_A2_PROVIDER_API
    if (block.valid) return {block.callback_start_ns, block.min_callback_gap_ns,
                             block.blocks_after, block.max_blocks_per_callback};
#else
    (void)block; // The simulated transport has no SDK timing payload.
#endif
#else
    (void)gpu; (void)count; (void)remaining;
#endif
    return {};
  }

private:
  // Zero means running. A real short gap always has a nonzero requirement
  // in the high word, leaving 1 available for other schedule failures.
  static constexpr std::uint64_t stoppedWithoutGap = 1;
  static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
  void stopDelivery(GpuNam& gpu) noexcept {
    const auto gap = schedule_.earlyCallback();
    const auto stop = gap.required_ns ? (std::uint64_t{gap.required_ns} << 32) | gap.observed_ns
                                      : stoppedWithoutGap;
    stop_.store(stop, std::memory_order_release);
    gpu.stopA2ForSchedule();
  }

  StageStatus status_{};
  CallbackSchedule schedule_{};
  std::atomic<std::uint64_t> stop_{0};
#if T3K_HAS_A2_PROVIDER_API
  std::string admissionId_;
  A2GpuLease lease_;
#endif
};

} // namespace t3k::a2
