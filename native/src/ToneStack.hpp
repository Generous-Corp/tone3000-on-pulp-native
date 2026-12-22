#pragma once

#include <pulp/signal/biquad.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>

namespace t3k {

class ToneStack {
public:
  void prepare(double sampleRate) {
    rate_ = static_cast<float>(sampleRate);
    active_ = false;
  }

  bool configure(bool enabled, std::array<float, 3> gains) {
    if (!enabled || gains == std::array<float, 3>{}) {
      active_ = false;
      return false;
    }
    if (active_ && gains_ == gains) return true;
    constexpr std::array frequencies{150.0f, 425.0f, 1800.0f};
    const std::array quality{0.707f, gains[1] < 0.0f ? 1.5f : 0.7f, 0.707f};
    for (auto& channel : filters_) {
      for (std::size_t band = 0; band < channel.size(); ++band) {
        auto& filter = channel[band];
        if (gains[band] == 0.0f) {
          filter.set_coefficients(pulp::signal::BiquadT<float>::Coefficients{1, 0, 0, 0, 0});
          filter.reset();
        } else {
          filter.set_coefficients(design(band, frequencies[band], quality[band], gains[band]));
          if (!active_) filter.reset();
        }
      }
    }
    gains_ = gains;
    active_ = true;
    return true;
  }

  float process(float sample, std::size_t channel) {
    for (auto& filter : filters_[channel])
      sample = filter.process(sample);
    return sample;
  }

  void syncMono() { filters_[1] = filters_[0]; }

private:
  pulp::signal::BiquadCoefficients design(std::size_t band, float frequency,
                                          float quality, float gainDb) const {
    // Use single-precision cookbook sections for the factory tone voicing.
    const float angle = (2.0f * std::numbers::pi_v<float> *
                         std::min(frequency, rate_ * 0.49f)) / rate_;
    const float sine = std::sin(angle);
    const float cosine = std::cos(angle);
    const float amplitude = std::sqrt(std::pow(10.0f, gainDb * 0.05f));
    if (band == 1) {
      const float alpha = sine / (2.0f * quality);
      const float feed = alpha * amplitude;
      const float feedback = alpha / amplitude;
      const float scale = 1.0f / (1.0f + feedback);
      const float middle = -2.0f * cosine * scale;
      return {(1.0f + feed) * scale, middle, (1.0f - feed) * scale,
              middle, (1.0f - feedback) * scale};
    }

    const float sum = amplitude + 1.0f;
    const float difference = band == 0 ? amplitude - 1.0f : 1.0f - amplitude;
    const float beta = sine * std::sqrt(amplitude) / quality;
    const float offset = difference * cosine;
    const float scale = 1.0f / (sum + offset + beta);
    return {amplitude * (sum - offset + beta) * scale,
            2.0f * amplitude * (difference - sum * cosine) * scale,
            amplitude * (sum - offset - beta) * scale,
            -2.0f * (difference + sum * cosine) * scale,
            (sum + offset - beta) * scale};
  }

  std::array<std::array<pulp::signal::BiquadT<float>, 3>, 2> filters_{};
  std::array<float, 3> gains_{};
  float rate_ = 48000.0f;
  bool active_ = false;
};

}  // namespace t3k
