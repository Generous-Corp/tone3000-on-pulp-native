#pragma once

#include "A2GpuStatus.hpp"
#include "A2ModelIdentity.hpp"

#include <pulp/gpu_audio/gpu_neural_model.hpp>
#include <pulp/runtime/crypto.hpp>

#include <cstdint>
#include <span>
#include <cstddef>
#include <string>

namespace t3k {

inline A2GpuExplanation explainA2Status(pulp::gpu_audio::GpuA2Status status) noexcept {
  using namespace pulp::gpu_audio;
  if (!status.requested) return explainA2Gpu("not_prepared");
  if (status.gpu_active != (status.refusal == GpuA2Refusal::None)) return explainA2Gpu("unknown");
  return explainA2Gpu(gpu_a2_refusal_name(status.refusal));
}

// The caller supplies the SDK calibration result and host timing. The model
// factory copies descriptors and weights. Keep the selected mono CPU kernel
// alive until the node releases. Host timing comes from the caller, never a
// guessed time based on one internal quantum.
template <class Factory = decltype(&pulp::gpu_audio::make_gpu_neural_model)>
inline pulp::gpu_audio::GpuNeuralModelResult makeA2Request(
    std::span<const uint8_t> bytes, double modelSize,
    const pulp::gpu_audio::GpuNeuralCpuKernel& cpu, pulp::gpu_audio::GpuA2HostSetup host,
    const pulp::gpu_audio::GpuA2CalibrationResult& calibration, uint32_t slots,
    uint32_t maxInflight, std::size_t* selectedIndex = nullptr,
    Factory makeModel = &pulp::gpu_audio::make_gpu_neural_model,
    std::string* selectedModelId = nullptr, std::string* selectedArtifactSha = nullptr) {
  using namespace pulp::gpu_audio;
  // Match the Pulp A2 session limits before allocating imported weights.
  if (slots < 2 || slots > 64 || !maxInflight || maxInflight > slots)
    return {{}, GpuNeuralModelError::ShapeMismatch};
  const auto model = importA2Model(bytes, modelSize);
  if (!model)
    return {{}, GpuNeuralModelError::ShapeMismatch};
  GpuA2Session::Config session;
  session.kind = model->kind == A2Model::Kind::Lite ? GpuA2Kind::Lite : GpuA2Kind::Full;
  session.sample_rate = A2Model::sampleRate;
  session.block_size = A2Model::blockSize;
  session.weights = model->weights;
  session.slots = slots;
  if (session.weights.size() != gpu_a2_weight_count(session.kind))
    return {{}, GpuNeuralModelError::ShapeMismatch};

  const auto digest = pulp::runtime::sha256_hex(bytes.data(), bytes.size());
  const auto tierId = a2TierId(*model);
  GpuNeuralModelRequest request;
  request.family = NeuralFamily::Custom;
  request.manifest = {
      .model_id = tierId,
      .architecture = "nam.wavenet", .model_version = "0.7.0",
      .artifact_id = digest, .artifact_sha256 = digest, .license = "unspecified", .runtime = "nam",
      .artifact_size_bytes = bytes.size(), .sample_rate_hz = session.sample_rate,
      .redistributable = false, .local_research = true};
  request.block_size = session.block_size;
  request.channel_kernels = std::span(&cpu, 1);
  request.gpu_max_inflight = maxInflight;
  request.a2_gpu = &session;
  request.a2_calibration = calibration;
  request.a2_host = host;
  auto result = makeModel(request);
  if (result) {
    if (selectedModelId) *selectedModelId = tierId;
    if (selectedArtifactSha) *selectedArtifactSha = digest;
    if (selectedIndex) *selectedIndex = model->index;
  }
  return result;
}

} // namespace t3k
