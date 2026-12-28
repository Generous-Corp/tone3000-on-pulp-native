#pragma once

#include "GpuNam.hpp"
#include "NamTiers.hpp"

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
  void load(std::span<const uint8_t> bytes) {
    if (containsNamNul(bytes)) throw std::runtime_error("Invalid NAM document: raw NUL byte");
    const auto eligibility = inspectGpuEligibility(bytes);
    const auto document = nlohmann::json::parse(bytes.begin(), bytes.end());
    auto model = nam::get_dsp(document);
    if (!model || model->NumInputChannels() != 1 || model->NumOutputChannels() != 1)
      throw std::runtime_error("Expected a mono NAM model");
    const double rate = model->GetExpectedSampleRate();
    if (rate > 0.0 && rate != 48000.0)
      throw std::runtime_error("The preview supports 48 kHz NAM models");
    const double loudness = model->HasLoudness() ? model->GetLoudness() : 1.0;
    NamTiers tiers(dynamic_cast<const nam::SlimmableModel*>(model.get()), document, eligibility);
    // Validation can throw. Keep the active stage intact until it succeeds,
    // then join the old shadow before replacing the model it borrows.
    gpu_.reset();
    active_ = false;
    startupPadding_ = 0;
    gpuProblem_ = {};
    gpuEligibility_ = eligibility;
    loudness_ = std::isfinite(loudness) && loudness >= -100.0 && loudness <= 0.0
        ? std::optional<float>(static_cast<float>(loudness)) : std::nullopt;
    tiers_ = std::move(tiers);
    model_ = std::move(model);
  }

  void prepare(double rate, int maxFrames, float modelSize = 0.0f,
               std::span<const uint8_t> gpuModel = {}, bool preserveGpuDelay = false) {
    prepareImpl(rate, maxFrames, modelSize, gpuModel, GpuNam::ShadowPolicy::Worker, true, nullptr,
                preserveGpuDelay);
  }

private:
  friend struct NamStageTestAccess;
  friend struct RenderShadowReport;
  void prepareImpl(double rate, int maxFrames, float modelSize, std::span<const uint8_t> gpuModel,
                   GpuNam::ShadowPolicy shadowPolicy, bool runTransportWorker,
                   NamShadowObserver* observer, bool preserveGpuDelay = false) {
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
                                runTransportWorker, observer, preserveGpuDelay);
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

public:
  [[nodiscard]] bool active() const noexcept { return active_; }
  [[nodiscard]] std::size_t chunkSize() const noexcept { return input_.size(); }
  [[nodiscard]] auto tierOptions(float size) const noexcept { return tiers_.at(size); }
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
  float delayDry(float sample) noexcept { return gpu_ ? gpu_->delayDry(sample) : sample; }
  NAM_SAMPLE* input() noexcept { return input_.data(); }

  const NAM_SAMPLE* process(std::size_t frames, GpuRigProtection& protection) {
    if (gpu_) {
      startupPadding_ -= std::min(startupPadding_, frames);
      gpu_->processBlock(input_.data(), output_.data(), frames, protection);
      return output_.data();
    }
    NAM_SAMPLE* inputs[] = {input_.data()};
    NAM_SAMPLE* outputs[] = {output_.data()};
    model_->process(inputs, outputs, static_cast<int>(frames));
    return output_.data();
  }

private:
  std::unique_ptr<nam::DSP> model_;
  NamTiers tiers_;
  std::optional<float> loudness_;
  std::vector<NAM_SAMPLE> input_, output_;
  std::unique_ptr<GpuNam> gpu_;
  std::string_view gpuProblem_;
  std::size_t startupPadding_ = 0;
  bool active_ = false;
  GpuEligibility gpuEligibility_ = GpuEligibility::Empty;
};

}  // namespace t3k
