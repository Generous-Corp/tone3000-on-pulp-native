#pragma once

#include "GpuNam.hpp"

#include <NAM/get_dsp.h>
#include <NAM/slimmable.h>
#include <pulp/runtime/log.hpp>

#include <algorithm>
#include <cmath>
#include <optional>
#include <span>
#include <stdexcept>
#include <vector>

namespace t3k {

class NamStage {
public:
  using LoadHook = void (*)(void*) noexcept;

  void load(std::span<const uint8_t> bytes) {
    // The CPU shadow state held by a live GPU node points at model_. Quiesce
    // that node before replacing the DSP so a pending worker callback cannot
    // dereference the old model.
    if (loadHook_) loadHook_(loadHookContext_);
    gpu_.reset();
    active_ = false;
    startupPadding_ = 0;
    if (containsNamNul(bytes)) throw std::runtime_error("Invalid NAM document: raw NUL byte");
    gpuEligibility_ = inspectGpuEligibility(bytes);
    auto model = nam::get_dsp(nlohmann::json::parse(bytes.begin(), bytes.end()));
    if (!model || model->NumInputChannels() != 1 || model->NumOutputChannels() != 1)
      throw std::runtime_error("Expected a mono NAM model");
    const double rate = model->GetExpectedSampleRate();
    if (rate > 0.0 && rate != 48000.0)
      throw std::runtime_error("The preview supports 48 kHz NAM models");
    const double loudness = model->HasLoudness() ? model->GetLoudness() : 1.0;
    loudness_ = std::isfinite(loudness) && loudness >= -100.0 && loudness <= 0.0
        ? std::optional<float>(static_cast<float>(loudness)) : std::nullopt;
    model_ = std::move(model);
  }

  void prepare(double rate, int maxFrames, float modelSize = 0.0f,
               std::span<const uint8_t> gpuModel = {},
               GpuNam::ShadowPolicy shadowPolicy = GpuNam::ShadowPolicy::Worker,
               bool runTransportWorker = true) {
    gpu_.reset();
    startupPadding_ = 0;
    gpuProblem_ = {};
    active_ = false;
    if (!model_) return;
    if (rate != 48000.0) {
      pulp::runtime::log_warn("NAM bypassed: preview requires 48 kHz audio, host is at {} Hz", rate);
      return;
    }
    input_.resize(static_cast<std::size_t>(std::clamp(maxFrames, 1, 256)));
    output_.resize(input_.size());
    if (!gpuModel.empty()) {
      if (gpuEligibility_ != GpuEligibility::Eligible) {
        gpuProblem_ = gpuEligibilityText(gpuEligibility_);
      } else if (hasTiers()) {
        gpuProblem_ = "GPU audio does not support slimmable NAM models";
      } else {
        try {
          gpu_ = GpuNam::create(gpuModel, *model_, gpuProblem_, shadowPolicy,
                                runTransportWorker);
        } catch (const std::exception& error) {
          gpuProblem_ = "GPU model preparation failed";
          pulp::runtime::log_warn("GPU NAM preparation failed: {}", error.what());
        }
      }
    }
    const int cpuBufferSize = static_cast<int>(input_.size());
    if (!gpu_)
      model_->ResetAndPrewarm(rate, cpuBufferSize);
    startupPadding_ = gpu_ ? GpuNam::latency : 0;
    if (auto* slimmable = dynamic_cast<nam::SlimmableModel*>(model_.get()))
      slimmable->SetSlimmableSize(modelSize);
    active_ = true;
  }

  [[nodiscard]] bool active() const noexcept { return active_; }
  [[nodiscard]] std::size_t chunkSize() const noexcept { return input_.size(); }
  [[nodiscard]] bool hasTiers() const noexcept { return dynamic_cast<nam::SlimmableModel*>(model_.get()); }
  [[nodiscard]] float normalizationGain(float targetDb) const noexcept {
    return loudness_ ? std::pow(10.0f, (targetDb - *loudness_) * 0.05f) : 1.0f;
  }
  int latencySamples() const noexcept { return gpu_ ? GpuNam::latency : 0; }
  std::size_t startupPadding() const noexcept { return startupPadding_; }
  std::string_view gpuProblem() const noexcept { return gpuProblem_; }
  GpuEligibility gpuEligibility() const noexcept { return gpuEligibility_; }
  auto gpuTransportStatus() const noexcept {
    return gpu_ ? gpu_->transportStatus() : pulp::gpu_audio::GpuAudioStatus{};
  }
  GpuNam::Delivery gpuDelivery() const noexcept { return gpu_ ? gpu_->delivery() : GpuNam::Delivery{}; }
  bool gpuShadowWorkerObserved() const noexcept {
    return gpu_ && gpu_->shadowWorkerObserved();
  }
  bool gpuShadowInlineObserved() const noexcept {
    return gpu_ && gpu_->shadowInlineObserved();
  }
  std::uint64_t gpuShadowProcessCalls() const noexcept {
    return gpu_ ? gpu_->shadowProcessCalls() : 0;
  }
#if defined(T3K_GPU_NAM_TEST_SEAM)
  std::uintptr_t gpuShadowProcessThreadToken() const noexcept {
    return gpu_ ? gpu_->shadowProcessThreadToken() : 0;
  }
  void pumpGpuTransport(std::uint32_t maxBlocks = 0) noexcept {
    if (gpu_) gpu_->pumpTransport(maxBlocks);
  }
#endif
  void setGpuShadowProcessGate(NamCpuKernelState::ProcessGate gate, void* context) noexcept {
    if (gpu_) gpu_->setShadowProcessGate(gate, context);
  }
  void setLoadHook(LoadHook hook, void* context) noexcept {
    loadHookContext_ = context;
    loadHook_ = hook;
  }
  float delayDry(float sample) noexcept { return gpu_ ? gpu_->delayDry(sample) : sample; }
  NAM_SAMPLE* input() noexcept { return input_.data(); }

  const NAM_SAMPLE* process(std::size_t frames) {
    if (gpu_) {
      startupPadding_ -= std::min(startupPadding_, frames);
      for (std::size_t i = 0; i < frames; ++i)
        output_[i] = gpu_->processSample(static_cast<float>(input_[i]));
      return output_.data();
    }
    NAM_SAMPLE* inputs[] = {input_.data()};
    NAM_SAMPLE* outputs[] = {output_.data()};
    model_->process(inputs, outputs, static_cast<int>(frames));
    return output_.data();
  }

private:
  std::unique_ptr<nam::DSP> model_;
  std::optional<float> loudness_;
  std::vector<NAM_SAMPLE> input_, output_;
  std::unique_ptr<GpuNam> gpu_;
  std::string_view gpuProblem_;
  std::size_t startupPadding_ = 0;
  bool active_ = false;
  GpuEligibility gpuEligibility_ = GpuEligibility::Empty;
  LoadHook loadHook_ = nullptr;
  void* loadHookContext_ = nullptr;
};

}  // namespace t3k
