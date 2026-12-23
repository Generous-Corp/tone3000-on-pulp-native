#pragma once

#include <pulp/signal/frequency_response.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace t3k {

enum class BlockEqType { lowCut, lowShelf, bell, highShelf, highCut };

struct BlockEqBand {
  BlockEqType type;
  float frequency;
  float gainDb;
  float q;
  bool operator==(const BlockEqBand&) const = default;

  bool active() const noexcept {
    return type == BlockEqType::lowCut || type == BlockEqType::highCut || std::abs(gainDb) >= .05f;
  }
};

struct BlockEqSettings {
  std::array<BlockEqBand, 6> bands{{
      {BlockEqType::lowShelf, 100, 0, .71f}, {BlockEqType::bell, 250, 0, 1},
      {BlockEqType::bell, 650, 0, 1}, {BlockEqType::bell, 1600, 0, 1},
      {BlockEqType::bell, 3500, 0, 1.4f}, {BlockEqType::highShelf, 8000, 0, .71f},
  }};
  bool enabled = true;
  bool pre = false;
  bool operator==(const BlockEqSettings&) const = default;

  bool active() const noexcept {
    return enabled && std::ranges::any_of(bands, &BlockEqBand::active);
  }

  bool valid() const noexcept {
    for (std::size_t i = 0; i < bands.size(); ++i) {
      const auto& band = bands[i];
      const bool typeValid = i == 0 ? band.type == BlockEqType::lowCut || band.type == BlockEqType::lowShelf
          : i + 1 == bands.size() ? band.type == BlockEqType::highCut || band.type == BlockEqType::highShelf
                                  : band.type == BlockEqType::bell;
      if (!typeValid || !(band.frequency >= 20 && band.frequency <= 20000 &&
                          std::abs(band.gainDb) <= 15 && band.q >= .1f && band.q <= 10))
        return false;
    }
    return true;
  }
};

class BlockEq {
public:
  class History {
  public:
    void retune(const BlockEq& eq) noexcept {
      for (std::size_t i = 0; i < active_.size(); ++i) {
        if (!eq.active_[i]) continue;
        const auto next = eq.coefficients_[i];
        const auto current = filters_.front()[i].coefficients();
        if (active_[i] && next.b0 == current.b0 && next.b1 == current.b1 &&
            next.b2 == current.b2 && next.a1 == current.a1 && next.a2 == current.a2) continue;
        for (auto& channel : filters_) {
          if (!active_[i]) channel[i].reset();
          channel[i].set_coefficients(next);
        }
      }
      active_ = eq.active_;
    }

    float process(float sample, std::size_t channel) noexcept {
      for (std::size_t i = 0; i < active_.size(); ++i)
        if (active_[i]) sample = filters_[channel][i].process(sample);
      return sample;
    }

  private:
    std::array<std::array<pulp::signal::BiquadT<float>, 6>, 2> filters_{};
    std::array<bool, 6> active_{};
  };

  BlockEq(const BlockEqSettings& settings, double rate) {
    using Type = pulp::signal::BiquadT<double>::Type;
    constexpr Type types[]{Type::highpass, Type::low_shelf, Type::peaking, Type::high_shelf, Type::lowpass};
    if (!settings.enabled) return;
    for (std::size_t i = 0; i < settings.bands.size(); ++i) {
      const auto& band = settings.bands[i];
      if (!band.active()) continue;
      pulp::signal::BiquadT<double> design;
      design.set_coefficients(types[static_cast<std::size_t>(band.type)], band.frequency, band.q, rate, band.gainDb);
      const auto c = design.coefficients();
      coefficients_[i] = {static_cast<float>(c.b0), static_cast<float>(c.b1), static_cast<float>(c.b2),
                          static_cast<float>(c.a1), static_cast<float>(c.a2)};
      active_[i] = true;
    }
  }

  bool active() const noexcept { return std::ranges::any_of(active_, [](bool active) { return active; }); }

  float magnitudeDb(double frequency, double rate) const {
    const double omega = pulp::signal::angular_frequency(frequency, rate);
    double magnitude = 1.0;
    for (std::size_t i = 0; i < active_.size(); ++i)
      if (active_[i]) magnitude *= pulp::signal::section_magnitude(coefficients_[i], omega);
    return pulp::signal::magnitude_to_db(magnitude);
  }

private:
  std::array<pulp::signal::BiquadCoefficients, 6> coefficients_{};
  std::array<bool, 6> active_{};
};

}  // namespace t3k
