#pragma once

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
  // Delivery counters are cumulative. The transport names its selected engine.
  if (status.selectedCpuStages)
    backend = status.gpuActive() ? "GPU + CPU fallback" : "CPU fallback";
  else if (status.selectedGpuStages != status.gpuStages)
    backend = "Audio engine unknown";
  auto text = std::string(backend);
  if (detail == GpuStatusDetail::Full)
    text += " · GPU blocks " + std::to_string(status.gpuBlocks) +
            " · Fallback " + std::to_string(status.fallbackBlocks);
  if (status.cpuStages > 0) text += " · CPU NAM " + std::to_string(status.cpuStages);
  text += " · +" + std::to_string(status.latencySamples) + " samples";
  return text;
}

}  // namespace t3k
