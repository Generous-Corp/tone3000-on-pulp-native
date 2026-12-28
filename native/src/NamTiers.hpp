#pragma once

#include "GpuEligibility.hpp"
#include <NAM/slimmable.h>

#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

namespace t3k {

namespace a2 {
struct SelectedTier {
  A2Model::Kind kind;
  std::size_t index;
};
} // namespace a2

// One snapshot for both editor controls. Selecting the active quality must
// preserve the exact saved size, including an intermediate or repeated tier.
struct NamTierOptions {
  enum class Selection { Low, Intermediate, High };
  Selection selected;
  bool a2;
  bool selectable;
  float lowSize, highSize;

  [[nodiscard]] bool high() const noexcept { return selected == Selection::High; }
  [[nodiscard]] bool low() const noexcept { return selected == Selection::Low; }
  [[nodiscard]] float sizeFor(bool upper) const noexcept { return upper ? highSize : lowSize; }
};

class NamTiers {
public:
  NamTiers() = default;
  NamTiers(const nam::SlimmableModel* model, const nlohmann::json& document, GpuEligibility eligibility) {
    if (eligibility == GpuEligibility::A2 && document.at("architecture") == "WaveNet") {
      const auto channels = document.at("config").at("layers").at(0).at("channels").get<uint32_t>();
      fixed_ = A2Model::kindFromValidatedChannels(channels);
      return;
    }
    if (!model) return;
    const auto limits = model->GetSlimmableSizeBreakpoints();
    const bool a2 = eligibility == GpuEligibility::A2 && document.at("architecture") == "SlimmableContainer";
    isA2Container_ = a2;
    if (limits.empty()) {
      if (a2 && document.at("config").at("submodels").size() == 1) {
        const auto& child = document.at("config").at("submodels").at(0).at("model");
        const auto channels = child.at("config").at("layers").at(0).at("channels").get<uint32_t>();
        const bool full = A2Model::kindFromValidatedChannels(channels) == A2Model::Kind::Full;
        choices_.push_back({0.0f, full, 0});
        (full ? full_ : lite_) = 0.0f;
      }
      return;
    }
    // ContainerModel uses the first strict upper bound. Keep only children
    // reachable with a normalized, serialized float. Rounding a double down
    // to float would select the previous child at some decimal boundaries.
    float start = 0.0f;
    for (std::size_t i = 0; i <= limits.size(); ++i) {
      if (i < limits.size() && limits[i] <= start) continue;
      bool full = false;
      if (a2) {
        const auto& child = document.at("config").at("submodels").at(i).at("model");
        const auto channels = child.at("config").at("layers").at(0).at("channels").get<uint32_t>();
        full = A2Model::kindFromValidatedChannels(channels) == A2Model::Kind::Full;
      }
      choices_.push_back({start, full, i});
      if (i == limits.size() || limits[i] > 1.0) break;
      start = static_cast<float>(limits[i]);
      if (start < limits[i]) start = std::nextafter(start, 1.0f);
    }
    if (a2) {
      for (const auto& choice : choices_) {
        auto& size = choice.full ? full_ : lite_;
        if (!size) size = choice.start;
      }
      // Prefer the original 0 and 1 controls whenever they select both kinds.
      if (choices_.front().full != choices_.back().full)
        (choices_.back().full ? full_ : lite_) = 1.0f;
    }
  }

  [[nodiscard]] std::optional<a2::SelectedTier> a2Selection(float size) const noexcept {
    if (!(size >= 0.0f && size <= 1.0f)) return {};
    if (fixed_) return a2::SelectedTier{*fixed_, 0};
    if (!isA2Container_ || choices_.empty()) return {};
    const auto& item = selection(size);
    return a2::SelectedTier{item.full ? A2Model::Kind::Full : A2Model::Kind::Lite, item.index};
  }

  [[nodiscard]] std::optional<NamTierOptions> at(float size) const noexcept {
    using Selection = NamTierOptions::Selection;
    if (choices_.size() == 1 && lite_.has_value() != full_.has_value()) {
      const auto& active = choices_.front();
      return NamTierOptions{active.full ? Selection::High : Selection::Low, true, false,
                            active.start, active.start};
    }
    if (choices_.size() < 2) return std::nullopt;
    const auto& active = selection(size);
    if (lite_ && full_)
      return NamTierOptions{active.full ? Selection::High : Selection::Low, true, true,
                            active.full ? *lite_ : size, active.full ? size : *full_};
    // Other slimmable models have size endpoints, not A2 quality labels.
    const bool low = active.start == 0.0f;
    const bool high = active.start == choices_.back().start;
    return NamTierOptions{low ? Selection::Low : high ? Selection::High : Selection::Intermediate,
                          false, true, low ? size : 0.0f, high ? size : 1.0f};
  }

private:
  struct Choice { float start; bool full; std::size_t index; };

  const Choice& selection(float size) const noexcept {
    const auto end = std::upper_bound(choices_.begin(), choices_.end(), size,
        [](float value, const Choice& choice) { return value < choice.start; });
    return end == choices_.begin() ? choices_.front() : *(end - 1);
  }

  bool isA2Container_ = false;
  std::optional<A2Model::Kind> fixed_;
  std::vector<Choice> choices_;
  std::optional<float> lite_, full_;
};

} // namespace t3k
