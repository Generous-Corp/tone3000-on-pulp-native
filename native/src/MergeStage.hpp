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
    for (auto& line : delays_) line.prepare(static_cast<int>(std::ceil(rate * .024)) + 3);
    delaySamples_.set_ramp_time(.04f, rate_);
    for (auto& gain : gains_) gain.set_ramp_time(.02f, rate_);
  }

  void reset(float offset, bool align, float leftGain, float rightGain) {
    for (auto& line : delays_) line.discard_history();
    written_ = 0;
    delaySamples_.set_immediate(0);
    setAlignment(offset, align);
    gains_[0].set_immediate(leftGain);
    gains_[1].set_immediate(rightGain);
  }

  void setAlignment(float offset, bool align) {
    const float bipolar = 2 * offset - 1;
    const float target = align && std::abs(bipolar) >= .001f ? bipolar * 24 * (rate_ * .001f) : 0;
    if (target != delaySamples_.target()) delaySamples_.set_target(target);
  }

  void process(std::span<float> left, std::span<float> right,
               float leftGain, float rightGain, bool stereo) {
    if (gains_[0].target() != leftGain) gains_[0].set_target(leftGain);
    if (gains_[1].target() != rightGain) gains_[1].set_target(rightGain);
    for (std::size_t i = 0; i < left.size(); ++i) {
      delays_[0].push(left[i]);
      delays_[1].push(right[i]);
      const float signedDelay = delaySamples_.next();
      const float amount = std::min(std::abs(signedDelay), static_cast<float>(std::max(0, written_ - 2)));
      written_ = std::min(written_ + 1, delays_[0].max_delay() + 2);
      if (amount > 0) {
        const int side = signedDelay < 0 ? 0 : 1;
        const auto& line = delays_[side];
        const int center = std::max(1, static_cast<int>(amount));
        auto delayed = side == 0 ? left : right;
        delayed[i] = pulp::signal::Interpolator::lagrange(amount - center,
            line.read(center - 1), line.read(center), line.read(center + 1), line.read(center + 2));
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
  std::array<pulp::signal::DelayLineT<float>, 2> delays_;
  pulp::signal::SmoothedValue<float> delaySamples_;
  std::array<pulp::signal::SmoothedValue<float>, 2> gains_;
  float rate_ = 48000;
  int written_ = 0;
};

}  // namespace t3k
