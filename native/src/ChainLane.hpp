#pragma once

#include <array>
#include <cstdint>

namespace t3k {

enum class ChainLane : uint8_t { left, head, right, tail };

struct LanePan {
  std::array<float, 2> position{0, 1};
  bool linked = true;
  bool operator==(const LanePan&) const = default;
};

struct ChainRouting {
  bool branched = false;
  bool merged = false;
  ChainLane appendLane() const { return merged ? ChainLane::tail : ChainLane::left; }
  bool operator==(const ChainRouting&) const = default;
};

}  // namespace t3k
