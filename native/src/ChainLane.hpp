#pragma once

#include <cstdint>

namespace t3k {

enum class ChainLane : uint8_t { left, head, right, tail };

struct ChainRouting {
  bool branched = false;
  bool merged = false;
  bool operator==(const ChainRouting&) const = default;
};

}  // namespace t3k
