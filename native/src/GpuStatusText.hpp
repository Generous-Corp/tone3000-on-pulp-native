#pragma once

#include "GpuEligibility.hpp"
#include "Processor.hpp"

#include <algorithm>
#include <string>
#include <utility>

namespace t3k {

enum class GpuStatusDetail { Full, Summary };

#if defined(T3K_HAS_A2_PREVIEW_RECORDS) && T3K_HAS_A2_PREVIEW_RECORDS
inline constexpr bool previewGpuStatusText = true;
#else
inline constexpr bool previewGpuStatusText = false;
#endif

inline std::string describeGpuStatus(const Processor::GpuStatus& status,
                                     GpuStatusDetail detail = GpuStatusDetail::Full) {
  const bool queuedA2Tail = previewGpuStatusText && status.a2QueuedGpuTail;
  const bool mixedA2Reserve = previewGpuStatusText && status.a2CpuReserve &&
      status.gpuActive();
  const bool protectedA2Reserve = previewGpuStatusText && status.a2CpuReserve &&
      !status.gpuActive();
  const auto pending = [&status, detail](std::string text) {
    if (previewGpuStatusText && status.pendingGpuSwitch)
      text += detail == GpuStatusDetail::Summary ? " · pending" :
          " · GPU switch pending until next host prepare";
    return text;
  };
  if (previewGpuStatusText && detail == GpuStatusDetail::Summary && status.pendingGpuSwitch) {
    const bool unknown = status.gpuStages &&
        status.activeGpuStages + status.primingStages + status.fallbackStages != status.gpuStages;
    std::string compact = queuedA2Tail || mixedA2Reserve ? "GPU + CPU fallback" :
        protectedA2Reserve ? "CPU fallback" :
        status.dropoutBlocks ? "Dropout · CPU" : unknown ? "Audio engine unknown" :
        status.mixedDeliveryHistory ? (status.fallbackStages ? "GPU + CPU fallback" : "GPU selected") :
        status.fallbackStages && status.gpuActive() ? "GPU + CPU fallback" :
        status.fallbackStages ? "CPU fallback" : status.gpuActive() ? "GPU audio" :
        status.gpuStages ? "GPU priming" : "CPU audio";
    if (status.problem == a1GpuSafetyReason) compact += " · A1 uses CPU here";
    else if (!status.a2Refusal.empty()) compact += " · A2 uses CPU";
    if (status.latencySamples) compact += " · +" + std::to_string(status.latencySamples);
    return pending(std::move(compact));
  }
  const auto delayText = [&] {
    const auto tenthMs = static_cast<unsigned>(status.latencySamples * 10000.0 /
                                              std::max(1.0, status.sampleRate) + .5);
    const auto samples = std::to_string(status.latencySamples);
    const auto millis = std::to_string(tenthMs / 10) + "." + std::to_string(tenthMs % 10);
    return detail == GpuStatusDetail::Full ? " · +" + samples + " samples (" + millis + " ms)"
                                           : " · +" + samples + "/" + millis + " ms";
  };
  const auto appendWorkers = [&](std::string& text) {
    if (status.a2RealtimeWorkers + status.a2FallbackWorkers == 0) return;
    text += " · A2 workers realtime " + std::to_string(status.a2RealtimeWorkers) +
            " · SDK fallback " + std::to_string(status.a2FallbackWorkers);
  };
  if (status.dropoutBlocks) {
    const bool full = detail == GpuStatusDetail::Full;
    std::string text = queuedA2Tail || mixedA2Reserve ? "GPU + CPU fallback" :
        protectedA2Reserve ? "CPU fallback" :
        full ? "Dropouts " + std::to_string(status.dropoutBlocks) : "Dropout";
    if (queuedA2Tail || mixedA2Reserve || protectedA2Reserve) {
      if (full) text += " · Dropouts " + std::to_string(status.dropoutBlocks);
    } else text += " · CPU until audio restarts";
    if (full)
      text += " · GPU blocks " + std::to_string(status.gpuBlocks) +
              " · Fallback " + std::to_string(status.fallbackBlocks) +
              " · Protected CPU " + std::to_string(status.protectedCpuBlocks);
    if (previewGpuStatusText) text += " · Missed GPU blocks " + std::to_string(status.missedGpuBlocks);
    if (full) appendWorkers(text);
    if (status.latencySamples)
      text += previewGpuStatusText ? delayText() : " · +" + std::to_string(status.latencySamples) + " samples";
    return pending(std::move(text));
  }
  if (!status.gpuStages || (!status.requested && !status.pendingGpuSwitch)) {
    std::string text = status.requested ? "CPU audio · GPU preferred" : "CPU audio";
    if (!status.problem.empty()) {
      const auto reason = detail == GpuStatusDetail::Summary && status.problemModel == GpuEligibility::A2 &&
                          !status.a2Summary.empty() ? status.a2Summary : status.problem;
      text += " · " + std::string(reason);
    }
    return pending(std::move(text));
  }
  // A delivery snapshot gives totals, not the order of GPU and CPU blocks.
  // In a mixed history only the selected engine is known.
  const char* backend = "GPU ready";
  if (queuedA2Tail || mixedA2Reserve)
    backend = "GPU + CPU fallback";
  else if (protectedA2Reserve)
    backend = "CPU fallback";
  else if (status.activeGpuStages + status.primingStages + status.fallbackStages != status.gpuStages)
    backend = "Audio engine unknown";
  else if (status.mixedDeliveryHistory)
    backend = status.fallbackStages
        ? (previewGpuStatusText && detail == GpuStatusDetail::Summary
               ? "GPU + CPU fallback" : "GPU selected + CPU fallback")
        : "GPU selected";
  else if (status.fallbackStages)
    backend = status.gpuActive() ? "GPU + CPU fallback" : "CPU fallback";
  else if (status.gpuActive())
    backend = "GPU audio";
  auto text = std::string(backend);
  if (previewGpuStatusText && detail == GpuStatusDetail::Full && status.requested && status.previewA2Measured)
    text += " · experimental A2 GPU; measured on this Mac";
  if (detail == GpuStatusDetail::Full)
    text += " · GPU blocks " + std::to_string(status.gpuBlocks) +
            " · Fallback " + std::to_string(status.fallbackBlocks);
  if (previewGpuStatusText && detail == GpuStatusDetail::Full)
    text += " · Missed GPU blocks " + std::to_string(status.missedGpuBlocks);
  else if (previewGpuStatusText)
    text += " · Miss " + std::to_string(status.missedGpuBlocks);
  if (detail == GpuStatusDetail::Full) appendWorkers(text);
  if (status.cpuStages > 0 || !status.a2Refusal.empty()) {
    if (status.cpuStages > 0)
      text += (previewGpuStatusText && detail == GpuStatusDetail::Summary ? " · CPU " : " · CPU NAM ") +
              std::to_string(status.cpuStages);
    // A delayed stage can coexist with a model that never started a GPU session.
    if (!status.problem.empty()) {
      auto reason = status.problem;
      if (detail == GpuStatusDetail::Summary) {
        switch (status.problemModel) {
          case GpuEligibility::A2: reason = status.a2Summary.empty() ? "A2 on CPU" : status.a2Summary; break;
          case GpuEligibility::UnsupportedRate: reason = "Needs 48 kHz model"; break;
          case GpuEligibility::NonWaveNet:
          case GpuEligibility::UnsupportedShape: reason = "Unsupported model"; break;
          case GpuEligibility::Empty: reason = "Model GPU failed"; break;
          case GpuEligibility::Eligible:
            if (status.problem != a1GpuSafetyReason) reason = "Model GPU failed";
            break;
        }
      }
      text += " · ";
      text += reason;
    }
  }
  text += previewGpuStatusText ? delayText() : " · +" + std::to_string(status.latencySamples) + " samples";
  return pending(std::move(text));
}

}  // namespace t3k
