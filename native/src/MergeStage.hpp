#pragma once

#include <pulp/signal/delay_line.hpp>
#include <pulp/signal/interpolator.hpp>
#include <pulp/signal/smoothed_value.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <span>

namespace t3k {

class MergeStage {
public:
  void prepare(double rate) {
    rate_ = static_cast<float>(rate);
    delay_.prepare(static_cast<int>(std::ceil(rate * .024)) + 3);
    delaySamples_.set_ramp_time(.04f, rate_);
    for (auto& gain : gains_) gain.set_ramp_time(.02f, rate_);
  }

  void reset(float offset, bool align, float leftGain, float rightGain) {
    const float bipolar = 2 * offset - 1;
    side_ = bipolar < 0 ? 0 : 1;
    const float amount = std::abs(bipolar);
    delay_.discard_history();
    written_ = 0;
    delaySamples_.set_immediate(0);
    delaySamples_.set_target(align && amount >= .001f ? amount * 24 * (rate_ * .001f) : 0);
    gains_[0].set_immediate(leftGain);
    gains_[1].set_immediate(rightGain);
  }

  void process(std::span<float> left, std::span<float> right,
               float leftGain, float rightGain, bool stereo) {
    if (gains_[0].target() != leftGain) gains_[0].set_target(leftGain);
    if (gains_[1].target() != rightGain) gains_[1].set_target(rightGain);
    auto delayed = side_ == 0 ? left : right;
    const bool align = delaySamples_.target() > 0;
    for (std::size_t i = 0; i < left.size(); ++i) {
      if (align) {
        delay_.push(delayed[i]);
        const float amount = std::min(delaySamples_.next(), static_cast<float>(std::max(0, written_ - 2)));
        written_ = std::min(written_ + 1, delay_.max_delay() + 2);
        if (amount > 0) {
          const int center = std::max(1, static_cast<int>(amount));
          delayed[i] = pulp::signal::Interpolator::lagrange(amount - center,
              delay_.read(center - 1), delay_.read(center), delay_.read(center + 1), delay_.read(center + 2));
        }
      }
      const float l = left[i] * gains_[0].next();
      const float r = right[i] * gains_[1].next();
      if (stereo) {
        left[i] = l;
        right[i] = r;
      } else {
        left[i] = right[i] = (l + r) * .5f;
      }
    }
  }

private:
  pulp::signal::DelayLineT<float> delay_;
  pulp::signal::SmoothedValue<float> delaySamples_;
  std::array<pulp::signal::SmoothedValue<float>, 2> gains_;
  float rate_ = 48000;
  int side_ = 0;
  int written_ = 0;
};

}  // namespace t3k
