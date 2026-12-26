#pragma once

#include "Processor.hpp"

#include <string>

namespace t3k {

inline std::string describeGpuStatus(const Processor::GpuStatus& status) {
  if (!status.requested || !status.gpuStages) {
    std::string text = status.requested ? "CPU audio · GPU preferred" : "CPU audio";
    if (!status.problem.empty()) text += " · " + std::string(status.problem);
    return text;
  }
  const char* backend = status.gpuBlocks == 0 ? "GPU ready" : "GPU audio";
  if (status.recovery != pulp::gpu_audio::GpuAudioRecoveryReason::None)
    backend = "CPU fallback";
  auto text = std::string(backend) + " · GPU blocks " + std::to_string(status.gpuBlocks) +
              " · Fallback " + std::to_string(status.fallbackBlocks);
  if (status.cpuStages > 0) text += " · CPU NAM " + std::to_string(status.cpuStages);
  text += " · +" + std::to_string(status.latencySamples) + " samples";
  return text;
}

}  // namespace t3k
