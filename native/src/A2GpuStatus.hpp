#pragma once

#include <string_view>

namespace t3k {

// For the control thread. The SDK owns admission. The host schedule can
// also stop delivery before the SDK reports a refusal.
struct A2GpuExplanation {
  std::string_view detail;
  std::string_view summary;
};

constexpr A2GpuExplanation explainA2Gpu(std::string_view reason) noexcept {
  if (reason == "none") return {};
  if (reason == "sdk_unavailable")
    return {"This build lacks the A2 GPU provider. Using CPU.", "A2 on CPU"};
  if (reason == "capacity_full" || reason == "stream_capacity")
    return {"Four A2 positions are already occupied. Using CPU.", "A2 GPU full"};
  if (reason == "other_process")
    return {"Another app is using A2 GPU audio. Using CPU.", "A2 GPU in use"};
  if (reason == "stream_count_unavailable")
    return {"This host cannot check the A2 GPU stream count. Using CPU.", "A2 count unavailable"};
#if !defined(T3K_HAS_A2_PREVIEW_RECORDS) || !T3K_HAS_A2_PREVIEW_RECORDS
  if (reason == "no_record")
    return {"No A2 GPU calibration was found for this Mac. Using CPU.", "A2 on CPU"};
#else
  if (reason == "no_record")
    return {"A2 GPU is not measured on this Mac and macOS build. Using CPU.", "A2 not measured"};
#endif
  if (reason == "preview_full_not_measured")
    return {"A2 Full GPU is not measured on this Mac and macOS build. Using CPU.",
            "A2 Full not measured"};
  if (reason == "preview_delay_unavailable")
    return {"GPU is not available at this delay on this Mac. Try Safer. Using CPU.",
            "A2: try Safer"};
  if (reason == "unreadable_record")
    return {"The A2 GPU calibration record is damaged or unreadable. Using CPU.",
            "A2 calibration unreadable"};
  if (reason == "synthetic_record")
    return {"A2 GPU calibration test data is not eligible. Using CPU.", "A2 test data"};
  if (reason == "wrong_model_or_slots")
    return {"A2 GPU calibration does not match this model or buffer setup. Using CPU.",
            "A2 setup changed"};
  if (reason == "wrong_sdk_build" || reason == "wrong_dawn_revision")
    return {"A2 GPU calibration does not match this Pulp SDK or Dawn runtime. Using CPU.",
            "A2 runtime changed"};
  if (reason == "wrong_hardware_model")
    return {"A2 GPU calibration does not match this Mac model. Using CPU.", "A2 hardware changed"};
  if (reason == "wrong_macos_build")
    return {"A2 GPU calibration does not match this macOS build. Using CPU.", "A2 macOS mismatch"};
  if (reason == "wrong_gpu")
    return {"A2 GPU calibration does not match this GPU. Using CPU.", "A2 GPU changed"};
  if (reason == "waiting_host_shape")
    return {"Waiting for steady 32, 64 or 128-frame audio callbacks. Using CPU.",
            "A2 GPU pending"};
  if (reason == "host_cell_not_measured")
    return {"This sample rate or buffer size has not been tested for A2 GPU. Using CPU.",
            "A2 on CPU"};
  if (reason == "more_instances_than_measured")
    return {"This number of A2 instances has not been tested. Using CPU.", "A2 instance limit"};
  if (reason == "too_few_samples")
    return {"A2 GPU calibration is incomplete. Using CPU.", "A2 test incomplete"};
  if (reason == "unstable_lite_tier")
    return {"A2 Lite missed audio deadlines on this Mac and macOS build. Using CPU.", "A2 Lite on CPU"};
  if (reason == "unstable_full_tier")
    return {"A2 Full missed audio deadlines on this Mac and macOS build. Using CPU.", "A2 Full on CPU"};
  if (reason == "failed_cell")
    return {"A2 GPU calibration did not qualify this sample rate and buffer size. Using CPU.", "A2 test failed"};
  if (reason == "no_callback_timing")
    return {"A2 GPU needs measured host callback timing. Using CPU.", "No A2 timing"};
  if (reason == "no_timing_approval")
    return {"No generated measured A2 timing approval is present. Using CPU.", "No A2 timing approval"};
  if (reason == "timing_approval_mismatch")
    return {"The measured A2 timing approval does not match this record or model tier. Using CPU.",
            "A2 timing mismatch"};
  if (reason == "timing_approval_incomplete")
    return {"The measured A2 timing approval is missing required lanes or cells. Using CPU.",
            "A2 timing incomplete"};
  if (reason == "timing_approval_inconsistent")
    return {"The measured A2 timing approval has conflicting records or calibration cells. Using CPU.",
            "A2 timing inconsistent"};
  if (reason == "timing_profile_unsupported")
    return {"This A2 timing profile is outside the measured host matrix. Using CPU.",
            "A2 timing unsupported"};
  if (reason == "worker_deadline_missed")
    return {"The A2 GPU worker missed a deadline during testing at this sample rate and buffer size. Using CPU.",
            "A2 worker test failed"};
  if (reason == "deadline_too_tight")
    return {"A2 GPU calibration does not meet this audio deadline. Using CPU.", "A2 time limit"};
  if (reason == "provider_unavailable")
    return {"The A2 GPU provider is unavailable. Using CPU.", "No A2 provider"};
  if (reason == "provider_disabled")
    return {"A2 GPU is disabled for this host. Using CPU.", "GPU disabled"};
  if (reason == "deadline_limit")
    return {"A2 GPU missed three deadlines. Using CPU until the host prepares audio again.", "A2 on CPU"};
  if (reason == "deadline_missed")
    return {"A2 GPU missed an audio deadline. Using CPU. Pause playback before retrying.", "A2 deadline missed"};
  if (reason == "early_callback")
    return {"The host called back too soon for A2 GPU audio. Using CPU. Pause playback before retrying.", "A2 callback too early"};
  if (reason == "delivery_stopped")
    return {"A2 GPU delivery stopped. Using CPU.", "A2 GPU stopped"};
  if (reason == "not_prepared")
    return {"A2 GPU is not prepared. Using CPU.", "A2 GPU not ready"};
  if (reason == "no_worker_priority")
    return {"A2 GPU could not get audio scheduling priority. Using CPU.", "A2 priority denied"};
  return {"A2 GPU is unavailable. Using CPU.", "A2 GPU unavailable"};
}

} // namespace t3k
