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
  BlockEq(const BlockEqSettings& settings, double rate) {
    using Type = pulp::signal::BiquadT<double>::Type;
    constexpr Type types[]{Type::highpass, Type::low_shelf, Type::peaking, Type::high_shelf, Type::lowpass};
    if (!settings.enabled) return;
    for (const auto& band : settings.bands) {
      if (!band.active()) continue;
      pulp::signal::BiquadT<double> design;
      design.set_coefficients(types[static_cast<std::size_t>(band.type)], band.frequency, band.q, rate, band.gainDb);
      for (auto& channel : filters_) channel[count_].set_coefficients(design.coefficients());
      ++count_;
    }
  }

  bool active() const noexcept { return count_ != 0; }

  float magnitudeDb(double frequency, double rate) const {
    const double omega = pulp::signal::angular_frequency(frequency, rate);
    double magnitude = 1.0;
    for (std::size_t i = 0; i < count_; ++i)
      magnitude *= pulp::signal::section_magnitude(filters_[0][i].coefficients(), omega);
    return pulp::signal::magnitude_to_db(magnitude);
  }

  float process(float sample, std::size_t channel = 0) noexcept {
    for (std::size_t i = 0; i < count_; ++i) sample = filters_[channel][i].process(sample);
    return sample;
  }

private:
  std::array<std::array<pulp::signal::BiquadT<float>, 6>, 2> filters_{};
  std::size_t count_ = 0;
};

}  // namespace t3k
