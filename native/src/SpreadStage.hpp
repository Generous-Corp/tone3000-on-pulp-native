#pragma once

#include <pulp/signal/delay_line.hpp>
#include <pulp/signal/interpolator.hpp>
#include <pulp/signal/linkwitz_riley.hpp>
#include <pulp/signal/smoothed_value.hpp>

#include <array>
#include <numbers>
#include <random>
#include <utility>

namespace t3k {

// Post-chain automatic double tracking for the mono signal route.
class SpreadStage {
public:
  void prepare(double rate) {
    rate_ = rate;
    delay_.prepare(static_cast<int>(std::ceil(rate * maximumDelayMs / 1000)) + 3);
    offsetStep_ = static_cast<float>(-std::expm1(-10 / rate));
    wobbleStep_ = static_cast<float>(-std::expm1(-2 * std::numbers::pi * .3 / rate));
    const double pole = 1 - static_cast<double>(wobbleStep_);
    const double variance = std::pow(wobbleStep_, 4) * (1 + pole * pole) /
                            (3 * std::pow(1 - pole * pole, 3));
    wobbleScale_ = static_cast<float>(1 / (3 * std::sqrt(variance)));
    for (std::size_t i = 0; i < allpassCoefficients_.size(); ++i) {
      const auto hz = std::min(300 * std::pow(20.0, static_cast<double>(i) / 5), .49 * rate);
      const auto tangent = std::tan(std::numbers::pi * hz / rate);
      allpassCoefficients_[i] = static_cast<float>((tangent - 1) / (tangent + 1));
    }
    for (auto* control : {&amount_, &wobble_, &crossoverMix_, &diffusion_})
      control->set_ramp_time(.025f, static_cast<float>(rate));
    amount_.set_immediate(0);
    crossoverControl_ = -1;
    running_ = false;
  }

  void setTarget(bool enabled, float offset, float wobble, float crossover,
                 bool crossoverEnabled, bool diffusionEnabled) {
    if (!running_ && !enabled) return;
    const float bipolar = 2 * offset - 1;
    offsetTarget_ = std::abs(bipolar) < .005f ? 0 : bipolar * 24;
    if (!running_) {
      running_ = true;
      offset_ = offsetTarget_;
      amount_.set_immediate(0);
      wobble_.set_immediate(wobble);
      crossoverMix_.set_immediate(crossoverEnabled);
      diffusion_.set_immediate(diffusionEnabled);
      crossover_.reset();
      delay_.discard_history();
      allpassHistory_.fill(0);
      wobbleLow_ = wobbleHigh_ = 0;
    }
    if (crossover != crossoverControl_) {
      crossoverControl_ = crossover;
      const auto hz = std::min(32.5 * std::pow(16., crossover), .49 * rate_);
      crossover_.set_frequency_precise(hz, rate_);
    }
    setTargetIfChanged(amount_, enabled);
    setTargetIfChanged(wobble_, wobble);
    setTargetIfChanged(crossoverMix_, crossoverEnabled);
    setTargetIfChanged(diffusion_, diffusionEnabled);
  }

  bool running() const { return running_; }
  void stop() { running_ = false; }

  std::pair<float, float> process(float left, float right) {
    auto [lowBand, highBand] = crossover_.process(left);
    const float crossoverMix = crossoverMix_.next();
    const float low = static_cast<float>(lowBand) * crossoverMix;
    const float high = left + (static_cast<float>(highBand) - left) * crossoverMix;
    delay_.push(high);

    const float depth = wobble_.next();
    if (depth > 0) {
      const float noise = 2 * std::generate_canonical<float, 24>(random_) - 1;
      wobbleHigh_ += wobbleStep_ * (noise - wobbleHigh_);
      wobbleLow_ += wobbleStep_ * (wobbleHigh_ - wobbleLow_);
    }
    offset_ += offsetStep_ * (offsetTarget_ - offset_);
    const float magnitude = std::abs(offset_);
    const float modulation = 1.2f * depth * std::clamp(wobbleLow_ * wobbleScale_, -1.f, 1.f);
    const float delay = std::clamp(magnitude + modulation, 0.f, maximumDelayMs) *
                        static_cast<float>(rate_ / 1000);
    const int center = std::max(1, static_cast<int>(delay));
    float lag = pulp::signal::Interpolator::lagrange(delay - center,
        delay_.read(center - 1), delay_.read(center), delay_.read(center + 1), delay_.read(center + 2));

    float diffused = lag;
    for (std::size_t i = 0; i < allpassHistory_.size(); ++i) {
      const float next = diffused - allpassCoefficients_[i] * allpassHistory_[i];
      diffused = allpassCoefficients_[i] * next + allpassHistory_[i];
      allpassHistory_[i] = next;
    }
    lag += (diffused - lag) * diffusion_.next();
    constexpr float lagGain = 1.1885022f;  // +1.5 dB
    lag = high + (lag * lagGain - high) * std::min(magnitude, 1.f);
    const float reference = low + high;
    const float delayed = low + lag;
    const float wet = amount_.next();
    running_ = wet > 0 || amount_.is_smoothing();
    return {left + ((offset_ >= 0 ? reference : delayed) - left) * wet,
            right + ((offset_ >= 0 ? delayed : reference) - right) * wet};
  }

private:
  static void setTargetIfChanged(pulp::signal::SmoothedValue<float>& control, float value) {
    if (control.target() != value) control.set_target(value);
  }

  static constexpr float maximumDelayMs = 25.2f;
  double rate_ = 48000;
  float offset_ = 0, offsetTarget_ = 0, offsetStep_ = 0;
  float wobbleHigh_ = 0, wobbleLow_ = 0, wobbleStep_ = 0, wobbleScale_ = 0;
  float crossoverControl_ = -1;
  bool running_ = false;
  std::minstd_rand random_{std::random_device{}()};
  std::array<float, 6> allpassCoefficients_{}, allpassHistory_{};
  pulp::signal::DelayLineT<float> delay_;
  pulp::signal::LinkwitzRiley64 crossover_;
  pulp::signal::SmoothedValue<float> amount_, wobble_, crossoverMix_, diffusion_;
};

}  // namespace t3k
