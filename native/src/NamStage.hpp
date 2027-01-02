#pragma once

#include "A2CallbackWindow.hpp"
#include "A2ObservedBlock.hpp"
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
#include <utility>
#include <vector>

namespace t3k {

class NamStage {
public:
  NamStage() = default;
  NamStage(NamStage&& other) noexcept { *this = std::move(other); }

  // Move only on the control thread with both stages quiescent. Memberwise
  // assignment would retire the old model and lease before the node that
  // borrows them. Join the old workers first, just as load() does.
  NamStage& operator=(NamStage&& other) noexcept {
    if (this == &other) return *this;
    gpu_.reset();
    a2_ = std::move(other.a2_);
    model_ = std::move(other.model_);
    tiers_ = std::exchange(other.tiers_, {});
    loudness_ = std::exchange(other.loudness_, {});
    input_ = std::move(other.input_);
    output_ = std::move(other.output_);
    gpu_ = std::move(other.gpu_);
    gpuProblem_ = std::exchange(other.gpuProblem_, {});
    active_ = std::exchange(other.active_, false);
    gpuEligibility_ = std::exchange(other.gpuEligibility_, GpuEligibility::Empty);
    return *this;
  }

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
    a2_.clear();
    active_ = false;
    gpuProblem_ = {};
    gpuEligibility_ = eligibility;
    loudness_ = std::isfinite(loudness) && loudness >= -100.0 && loudness <= 0.0
        ? std::optional<float>(static_cast<float>(loudness)) : std::nullopt;
    tiers_ = std::move(tiers);
    model_ = std::move(model);
  }

  void prepare(double rate, int maxFrames, float modelSize = 0.0f,
               std::span<const uint8_t> gpuModel = {}, double hostRate = 0.0,
               A2RuntimeConfig runtime = {}, bool preserveGpuDelay = false,
               bool replacingDelayedA2 = false, int hostFrames = -1, a2::HostCells* cells = nullptr,
               uint32_t a1LeadBlocks = 2, bool explicitGpuRequest = false) {
    prepareImpl(rate, maxFrames, modelSize, gpuModel, GpuNam::ShadowPolicy::Worker, true, nullptr,
                hostRate, runtime, preserveGpuDelay, replacingDelayedA2, hostFrames, cells,
                std::nullopt, a1LeadBlocks, explicitGpuRequest);
  }

private:
  friend struct NamStageTestAccess;
  friend struct RenderShadowReport;
  void prepareImpl(double rate, int maxFrames, float modelSize, std::span<const uint8_t> gpuModel,
                   GpuNam::ShadowPolicy shadowPolicy, bool runTransportWorker,
                   NamShadowObserver* observer, [[maybe_unused]] double hostRate = 0.0,
                   [[maybe_unused]] A2RuntimeConfig runtime = {}, bool preserveGpuDelay = false,
                   [[maybe_unused]] bool replacingDelayedA2 = false,
                   [[maybe_unused]] int hostFrames = -1, [[maybe_unused]] a2::HostCells* cells = nullptr,
                   std::optional<GpuHostIdentity> identityOverride = std::nullopt,
                   uint32_t a1LeadBlocks = 2, bool explicitGpuRequest = false) {
    gpu_.reset();
    a2_.clear();
    gpuProblem_ = {};
    active_ = false;
    if (!model_) return;
    if (rate != 48000.0) {
      pulp::runtime::log_warn("NAM bypassed: preview requires 48 kHz audio, host is at {} Hz", rate);
      return;
    }
    input_.resize(static_cast<std::size_t>(std::clamp(maxFrames, 1, 256)));
    output_.resize(input_.size());
    // Cache the same refusal even in CPU mode, before the GPU button is enabled.
    if (gpuEligibility_ == GpuEligibility::Eligible)
      gpuProblem_ = identityOverride ? a1GpuRefusal(*identityOverride) : currentA1GpuRefusal();
    if (gpuEligibility_ == GpuEligibility::A2) {
      const auto tier = tiers_.a2Selection(modelSize);
      a2_.select(tier);
#if T3K_HAS_A2_PROVIDER_API || (defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF)
      // The shadow borrows this exact tier from its first prewarm onward.
      if (auto* slimmable = dynamic_cast<nam::SlimmableModel*>(model_.get()))
        slimmable->SetSlimmableSize(modelSize);
      if (cells && !cells->hasCapacity && !gpuModel.empty()) {
        a2_.refuse("stream_capacity");
        replacingDelayedA2 = false;
      } else if (preserveGpuDelay && !gpuModel.empty())
        a2_.refuse("delivery_stopped");
      else {
        // Check every calibrated configuration without starting a provider.
        // A confirmed refusal must still retain the eligible rows so a later
        // callback-size change can promote the delayed CPU reserve.
        std::string_view problem = "host_cell_not_measured";
        if (cells && !cells->measured) {
          for (std::size_t i = 0; i < cells->cells.size(); ++i) {
            const int size = a2::ObservedBlock::sizes[i];
            a2::Host candidate;
            candidate.select(tier);
            if (size > maxFrames) candidate.refuse("host_cell_not_measured");
            else {
              candidate.prepare(hostRate, size, modelSize, *model_, {}, runtime, nullptr,
                                explicitGpuRequest);
              problem = candidate.preparationReason();
            }
            cells->cells[i] = candidate.status(nullptr);
            cells->any |= cells->cells[i].eligible;
          }
          cells->measured = true;
        }
        if (cells && (gpuModel.empty() || !hostFrames)) {
          a2_.refuse("waiting_host_shape");
          replacingDelayedA2 |= cells->any && !gpuModel.empty();
        } else if (cells) {
          const auto selected = cells->select(
              static_cast<a2::ObservedBlock::Token>(hostFrames), a2_.status(nullptr));
          if (!selected.eligible) {
            a2_.refuse(selected.reason.empty() ? problem : selected.reason);
            replacingDelayedA2 |= cells->any && !gpuModel.empty();
          } else {
            gpu_ = a2_.prepare(hostRate, hostFrames, modelSize, *model_, gpuModel, runtime, observer,
                               explicitGpuRequest);
          }
        } else {
          gpu_ = a2_.prepare(hostRate, hostFrames < 0 ? maxFrames : hostFrames, modelSize,
                             *model_, gpuModel, runtime, observer, explicitGpuRequest);
        }
      }
      // The guard inhibits every provider start. Carry delay only for a
      // previously delayed slot, including on calibration/admission failure.
      if (!gpu_ && !gpuModel.empty() && replacingDelayedA2) {
        if (!tier || !runtime.valid()) throw std::runtime_error("Invalid delayed A2 tier");
        gpu_ = GpuNam::delayedCpu(gpuModel, runtime.lead, tier->index, observer);
        if (!gpu_) throw std::runtime_error("Could not prepare delayed A2 CPU reserve");
      }
#endif
      gpuProblem_ = a2_.status(gpu_.get()).explanation.detail;
    } else if (!gpuModel.empty() && gpuProblem_.empty()) {
      if (gpuEligibility_ != GpuEligibility::Eligible) {
        gpuProblem_ = gpuEligibilityText(gpuEligibility_);
      } else if (hasTiers()) {
        gpuProblem_ = "GPU audio does not support slimmable NAM models";
      } else {
        try {
          gpu_ = GpuNam::create(gpuModel, *model_, gpuProblem_, shadowPolicy,
                                runTransportWorker, observer, preserveGpuDelay, a1LeadBlocks);
        } catch (const std::exception& error) {
          gpuProblem_ = "GPU model preparation failed";
          pulp::runtime::log_warn("GPU NAM preparation failed: {}", error.what());
        }
      }
    }
    const int cpuBufferSize = static_cast<int>(input_.size());
    if (!gpu_) {
      model_->ResetAndPrewarm(rate, cpuBufferSize);
      if (auto* slimmable = dynamic_cast<nam::SlimmableModel*>(model_.get()))
        slimmable->SetSlimmableSize(modelSize);
    }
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
  int latencySamples() const noexcept { return gpu_ ? gpu_->latencySamples() : 0; }
  std::size_t startupPadding() const noexcept { return gpu_ ? gpu_->startupPadding() : 0; }
  std::string_view gpuProblem() const noexcept { return gpuProblem_; }
  GpuEligibility gpuEligibility() const noexcept { return gpuEligibility_; }
  auto a2Status() const noexcept { return a2_.status(gpu_.get()); }
  bool a2ProviderActive() const noexcept {
    return gpu_ && a2_.status(gpu_.get()).providerActive;
  }
  bool a2ReserveOnly() const noexcept {
    // Retain an already playing reserve even after its one promotion
    // attempt failed. Eligibility to retry is a separate decision.
    return gpu_ && !a2_.admitted() && gpu_->reserveOnly_;
  }
  bool a2Prepared() const noexcept { return gpu_ && a2_.admitted(); }
  bool a2QueuedGpuTail() const noexcept {
    return a2Prepared() && gpu_->reportedPath_.load(std::memory_order_acquire) ==
        GpuNam::Path::Warming;
  }
  bool a2CpuReserve() const noexcept {
    if (!a2Prepared()) return false;
    const auto path = gpu_->reportedPath_.load(std::memory_order_acquire);
    return path == GpuNam::Path::Transition || path == GpuNam::Path::Protected;
  }
  std::string_view a2AdmissionId() const noexcept {
#if T3K_HAS_A2_PROVIDER_API
    return a2_.admissionId();
#else
    return {};
#endif
  }

  // Audio writer only. Include every transport fallback after priming,
  // even if a missing block did not produce an audible shadow substitution.
  a2::CallbackWindow::Delivery a2CallbackDelivery() const noexcept {
    if (!a2Prepared()) return {};
    const auto counts = gpu_->audibleDelivery(UINT64_MAX);
    const bool protectedAudio = gpu_->usingReserve() || gpu_->path_ == GpuNam::Path::Warming ||
                                !gpu_->a2CanSubmit();
    return {.gpuBlocks = counts.gpu_blocks, .fallbackBlocks = counts.cpu_fallback_blocks,
            .live = !protectedAudio && gpu_->path_ == GpuNam::Path::Live,
            .protectedAudio = protectedAudio};
  }

  // Recover only a known host interruption or a specifically identified
  // late block. A generic stop can also mean a real provider failure.
  enum class IdleAction { keep, park, late };
#if T3K_HAS_A2_PROVIDER_API
  // What the provider reports. Its worker can stop between two reads, so the
  // recovery reason is read before and after the status.
  struct A2Report {
    pulp::gpu_audio::GpuAudioRecoveryReason before;
    pulp::gpu_audio::GpuA2Status status;
    pulp::gpu_audio::GpuAudioRecoveryReason after;
  };
  // The only decision about a new start. `stoppedByHost` means that the
  // provider still ran when this adapter stopped it for the callback schedule.
  // The SDK reports most transport faults as DeliveryStopped as well, so the
  // recovery reason has to name an offline render. The other harmless stop is
  // a block without callback timing, which this adapter sends after a stop.
  // A report that does not agree with itself keeps the CPU.
  static IdleAction idleAction(const A2Report& report, bool stoppedByHost, bool stoppedLocally) noexcept {
    using Reason = pulp::gpu_audio::GpuA2Refusal;
    using Recovery = pulp::gpu_audio::GpuAudioRecoveryReason;
    if (report.before != report.after) return IdleAction::keep;
    const auto refusal = report.status.refusal;
    switch (report.after) {
      case Recovery::None:
        return GpuNam::a2Running(report.status) && (!stoppedLocally || stoppedByHost)
            ? IdleAction::park : IdleAction::keep;
      case Recovery::ProviderFailure:
        if (refusal == Reason::DeadlineMissed) return IdleAction::late;
        return stoppedByHost && refusal == Reason::NoCallbackTiming ? IdleAction::park : IdleAction::keep;
      case Recovery::OfflineFence:
        return stoppedByHost && refusal == Reason::DeliveryStopped ? IdleAction::park : IdleAction::keep;
      default:
        return IdleAction::keep;
    }
  }
#endif
  IdleAction idleAction() const noexcept {
    if (!a2Prepared()) return IdleAction::keep;
#if T3K_HAS_A2_PROVIDER_API
    // Read the raw SDK status. a2Status() also maps a local stop to
    // DeliveryStopped, which would hide a pre-existing provider fault.
    const auto before = gpu_->recovery_reason();
    const auto status = gpu_->a2_status();
    const A2Report report{before, status, gpu_->recovery_reason()};
    const bool host = gpu_->a2StoppedByHost_.load(std::memory_order_acquire);
    return idleAction(report, host, gpu_->a2Protected_.load());
#elif defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
    if (gpu_->testDeadlineMissed_.load()) return IdleAction::late;
    if (gpu_->a2DeliveryActiveForTest() ||
        (gpu_->a2StoppedByHost_.load() && gpu_->testProviderActive_.load(std::memory_order_relaxed)))
      return IdleAction::park;
#endif
    return IdleAction::keep;
  }
  std::string_view a2PreparationReason() const noexcept { return a2_.preparationReason(); }
  // Quiescent host release. Join workers before returning their lease, and
  // keep the loaded model and tier metadata for the next prepare().
  void releaseA2() noexcept {
    if (gpuEligibility_ != GpuEligibility::A2) return;
    gpu_.reset();
    a2_.clear();
    gpuProblem_ = {};
    active_ = false;
  }

  // Control thread only, before publication. Carry the single audio writer's
  // delay without reading its cursors or retaining the old provider.
  void continueA2Tier(const NamStage& previous) {
    if (gpuEligibility_ != GpuEligibility::A2 || previous.gpuEligibility_ != GpuEligibility::A2 ||
        !gpu_ || !previous.gpu_ || previous.latencySamples() != latencySamples()) return;
    gpu_->continueTier(*previous.gpu_);
  }

  // The slot can be released while audio plays once the reserve owns the
  // sound. At the late limit that is all it takes, whatever stopped the
  // provider. Otherwise the release exists for a new start, so it also needs
  // the pause and a stop that allows one.
  bool canReleaseWhilePlaying(bool atLimit) const noexcept {
    return a2Prepared() && gpu_->reserveRunning_.load(std::memory_order_acquire) &&
           (atLimit || (gpu_->a2Paused_.load(std::memory_order_relaxed) && idleAction() != IdleAction::keep));
  }

  bool continueA2Idle(const NamStage& previous, bool playing) {
    if (!a2ReserveOnly() || !previous.a2Prepared() || previous.latencySamples() != latencySamples())
      return false;
    if (playing) {
      // The audio writer keeps exclusive use of this DSP and its cursors.
      // Only the shared owner changes, just like a capacity handoff.
      if (!previous.gpu_->reserveRunning_.load(std::memory_order_acquire)) return false;
      gpu_->continueDelay(previous.gpu_->delay_);
      return true;
    }
    const auto& history = previous.gpu_->delay_->history->resume;
    if (!history) return false;
    history->replay(*gpu_->delay_->reserve);
    gpu_->continueTier(*previous.gpu_);
    return true;
  }

  // A capacity retry is always for the same model and tier.
  bool continueA2Reserve(const NamStage& previous) noexcept {
    if (!a2Prepared() || previous.a2Prepared() || !previous.gpu_ || !previous.gpu_->reserveOnly_ ||
        previous.latencySamples() != latencySamples()) return false;
    gpu_->continueDelay(previous.gpu_->delay_);
    return true;
  }
  void beginA2Callback(std::uint64_t start, std::size_t frames, bool realtime,
                       bool currentObservation = true, bool resumed = false) noexcept {
    if (!a2Prepared()) return;
    if (resumed) gpu_->a2Paused_.store(true, std::memory_order_relaxed);
    // Both a pause and the late limit hand over to the reserve.
    a2_.beginCallback(*gpu_, start, frames, realtime, currentObservation && !resumed &&
                      !gpu_->a2AtLimit_.load(std::memory_order_relaxed));
  }
  // Control thread, for a retired stage that no callback can reach.
  void stopA2Worker() noexcept {
    if (a2Prepared()) gpu_->stopWorker();
  }
  // Control thread. The audio writer stops at its next callback.
  void stopA2AtLimit() noexcept {
    if (a2Prepared()) gpu_->a2AtLimit_.store(true, std::memory_order_relaxed);
  }
  auto gpuTransportStatus() const noexcept {
    return gpu_ ? gpu_->transportStatus() : pulp::gpu_audio::GpuAudioStatus{};
  }
  GpuNam::Delivery gpuDelivery() const noexcept { return gpu_ ? gpu_->delivery() : GpuNam::Delivery{}; }
  float delayDry(float sample) noexcept { return gpu_ ? gpu_->delayDry(sample) : sample; }
  NAM_SAMPLE* input() noexcept { return input_.data(); }

  const NAM_SAMPLE* process(std::size_t frames, GpuRigProtection& protection,
                            std::size_t remaining = 0) {
    if (gpu_) {
      const auto timing = a2_.admitted() ? a2_.timing(*gpu_, frames, remaining) : NamBlockTiming{};
      gpu_->processBlock(input_.data(), output_.data(), frames, protection, timing);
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
  // Destruction order is significant. Stop the node and both workers before
  // returning the lease and destroying the DSP borrowed by the CPU shadow.
  a2::Host a2_;
  std::unique_ptr<GpuNam> gpu_;
  std::string_view gpuProblem_;
  bool active_ = false;
  GpuEligibility gpuEligibility_ = GpuEligibility::Empty;
};

}  // namespace t3k
