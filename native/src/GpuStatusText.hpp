#pragma once

#include "GpuEligibility.hpp"
#include "Processor.hpp"

#include <string>

namespace t3k {

enum class GpuStatusDetail { Full, Summary };

inline std::string describeGpuStatus(const Processor::GpuStatus& status,
                                     GpuStatusDetail detail = GpuStatusDetail::Full) {
  if (!status.requested || !status.gpuStages) {
    std::string text = status.requested ? "CPU audio · GPU preferred" : "CPU audio";
    if (!status.problem.empty()) text += " · " + std::string(status.problem);
    return text;
  }
  const char* backend = status.gpuBlocks == 0 ? "GPU ready" : "GPU audio";
  // Prefer current engine selection over cumulative counts, except during
  // startup when fallback is the only audio that has reached the callback.
  if (status.selectedCpuStages)
    backend = status.gpuActive() ? "GPU + CPU fallback" : "CPU fallback";
  else if (status.selectedGpuStages != status.gpuStages)
    backend = "Audio engine unknown";
  else if (status.fallbackOnly())
    backend = "CPU fallback";
  auto text = std::string(backend);
  if (detail == GpuStatusDetail::Full)
    text += " · GPU blocks " + std::to_string(status.gpuBlocks) +
            " · Fallback " + std::to_string(status.fallbackBlocks);
  if (status.cpuStages > 0) {
    text += " · CPU NAM " + std::to_string(status.cpuStages);
    // A delayed stage can coexist with a model that never started a GPU session.
    if (!status.problem.empty()) {
      auto reason = status.problem;
      if (detail == GpuStatusDetail::Summary) {
        switch (status.problemModel) {
          case GpuEligibility::A2: reason = "A2 on CPU"; break;
          case GpuEligibility::UnsupportedRate: reason = "Needs 48 kHz model"; break;
          case GpuEligibility::NonWaveNet:
          case GpuEligibility::UnsupportedShape: reason = "Unsupported model"; break;
          case GpuEligibility::Empty:
          case GpuEligibility::Eligible: reason = "GPU unavailable"; break;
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
