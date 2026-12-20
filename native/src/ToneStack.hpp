#pragma once

#include <pulp/signal/biquad.hpp>
#include <pulp/signal/filter_design.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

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
    using Type = pulp::signal::Biquad64::Type;
    constexpr std::array types{Type::low_shelf, Type::peaking, Type::high_shelf};
    constexpr std::array frequencies{150.0f, 425.0f, 1800.0f};
    const std::array quality{0.707f, gains[1] < 0.0f ? 1.5f : 0.7f, 0.707f};
    for (auto& channel : filters_) {
      for (std::size_t band = 0; band < channel.size(); ++band) {
        auto& filter = channel[band];
        if (gains[band] == 0.0f) {
          filter.set_coefficients(pulp::signal::Biquad64::Coefficients{1, 0, 0, 0, 0});
          filter.reset();
        } else if (band == 0) {
          // Convert the shelf's Q into the slope expected by FilterDesign.
          const float amplitude = std::pow(10.0f, gains[band] / 40.0f);
          const float inverseQSquared = 1.0f / (quality[band] * quality[band]);
          const float slope = 1.0f / (1.0f + (inverseQSquared - 2.0f) /
                                               (amplitude + 1.0f / amplitude));
          filter.set_coefficients(pulp::signal::FilterDesign::low_shelf(
              std::min(frequencies[band], rate_ * 0.49f), gains[band], rate_, slope));
          if (!active_) filter.reset();
        } else {
          filter.set_coefficients(types[band], std::min(frequencies[band], rate_ * 0.49f),
                                  quality[band], rate_, gains[band]);
          if (!active_) filter.reset();
        }
      }
    }
    gains_ = gains;
    active_ = true;
    return true;
  }

  float process(float sample, std::size_t channel) {
    double filtered = sample;
    for (auto& filter : filters_[channel])
      filtered = filter.process(filtered);
    return static_cast<float>(filtered);
  }

  void syncMono() { filters_[1] = filters_[0]; }

private:
  std::array<std::array<pulp::signal::Biquad64, 3>, 2> filters_{};
  std::array<float, 3> gains_{};
  float rate_ = 48000.0f;
  bool active_ = false;
};

}  // namespace t3k
