#pragma once

// Include alongside the approval consumer. A strict object linked into a
// preview image must remain detectable even without any measured timing.
#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
#if (defined(T3K_HAS_A2_CALIBRATION_APPROVALS) && T3K_HAS_A2_CALIBRATION_APPROVALS) || \
    (defined(T3K_HAS_A2_MEASURED_TIMING_APPROVALS) && T3K_HAS_A2_MEASURED_TIMING_APPROVALS)
#error "A2 preview records cannot be combined with strict approvals"
#endif
#endif

#if defined(__APPLE__) && defined(T3K_HAS_A2_CALIBRATION_APPROVALS) && T3K_HAS_A2_CALIBRATION_APPROVALS
namespace t3k::a2 {
[[gnu::used]] static constexpr char strictCalibrationIdentity[] = "T3K-A2-STRICT-CALIBRATION-v1";
} // namespace t3k::a2
#endif
