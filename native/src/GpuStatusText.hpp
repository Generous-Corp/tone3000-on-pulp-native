#pragma once

#include "GpuEligibility.hpp"
#include "Processor.hpp"

#include <string>

namespace t3k {

enum class GpuStatusDetail { Full, Summary };

inline std::string describeGpuStatus(const Processor::GpuStatus& status,
                                     GpuStatusDetail detail = GpuStatusDetail::Full) {
  const auto appendWorkers = [&](std::string& text) {
    if (status.a2RealtimeWorkers + status.a2FallbackWorkers == 0) return;
    text += " · A2 workers realtime " + std::to_string(status.a2RealtimeWorkers) +
            " · SDK fallback " + std::to_string(status.a2FallbackWorkers);
  };
  if (status.dropoutBlocks) {
    const bool full = detail == GpuStatusDetail::Full;
    std::string text = full ? "Dropouts " + std::to_string(status.dropoutBlocks) : "Dropout";
    text += " · CPU until audio restarts";
    if (full)
      text += " · GPU blocks " + std::to_string(status.gpuBlocks) +
              " · Fallback " + std::to_string(status.fallbackBlocks) +
              " · Protected CPU " + std::to_string(status.protectedCpuBlocks);
    if (full) appendWorkers(text);
    if (status.latencySamples)
      text += " · +" + std::to_string(status.latencySamples) + " samples";
    return text;
  }
  if (!status.requested || !status.gpuStages) {
    std::string text = status.requested ? "CPU audio · GPU preferred" : "CPU audio";
    if (!status.problem.empty()) {
      const auto reason = detail == GpuStatusDetail::Summary && status.problemModel == GpuEligibility::A2 &&
                          !status.a2Summary.empty() ? status.a2Summary : status.problem;
      text += " · " + std::string(reason);
    }
    return text;
  }
  // A delivery snapshot gives totals, not the order of GPU and CPU blocks.
  // In a mixed history only the selected engine is known.
  const char* backend = "GPU ready";
  if (status.activeGpuStages + status.primingStages + status.fallbackStages != status.gpuStages)
    backend = "Audio engine unknown";
  else if (status.mixedDeliveryHistory)
    backend = status.fallbackStages ? "GPU selected + CPU fallback" : "GPU selected";
  else if (status.fallbackStages)
    backend = status.gpuActive() ? "GPU + CPU fallback" : "CPU fallback";
  else if (status.gpuActive())
    backend = "GPU audio";
  auto text = std::string(backend);
  if (detail == GpuStatusDetail::Full)
    text += " · GPU blocks " + std::to_string(status.gpuBlocks) +
            " · Fallback " + std::to_string(status.fallbackBlocks);
  if (detail == GpuStatusDetail::Full) appendWorkers(text);
  if (status.cpuStages > 0 || !status.a2Refusal.empty()) {
    if (status.cpuStages > 0) text += " · CPU NAM " + std::to_string(status.cpuStages);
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
  text += " · +" + std::to_string(status.latencySamples) + " samples";
  return text;
}

}  // namespace t3k
