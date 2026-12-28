#pragma once

#include "src/A2CalibrationResources.hpp"
#include <string_view>

namespace t3k::fixtures {

// These test images contain no calibration resources. Expect the specific
// CPU explanation on a held host, even without a matching resource. Keep
// this oracle independent of the product's timing selector.
constexpr std::string_view expectedA2Refusal(std::string_view id) {
  if (id == "MacBookPro18,4-26C62-lite.json") return "unstable_lite_tier";
  if (id == "MacBookPro18,4-26C62-full.json") return "unstable_full_tier";
  return "no_record";
}

static_assert(expectedA2Refusal("MacBookPro18,4-26C63-lite.json") == "no_record");
static_assert(expectedA2Refusal("Mac17,7-26C62-full.json") == "no_record");

} // namespace t3k::fixtures
