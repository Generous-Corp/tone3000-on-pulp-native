#pragma once

#include <chrono>

namespace t3k {

// Runs on the editor thread. A transient refresh failure must never turn the
// editor's frame clock into a token endpoint retry loop.
class CatalogRefreshPolicy {
public:
  using Clock = std::chrono::steady_clock;
  constexpr bool canRefresh(Clock::time_point now, bool needsAccessToken,
                            bool hasRefreshToken, bool noDeviceCode,
                            bool noRefreshInFlight) const noexcept {
    return needsAccessToken && hasRefreshToken && noDeviceCode &&
           noRefreshInFlight && now >= nextRefresh_;
  }
  constexpr void defer(Clock::time_point now) noexcept {
    nextRefresh_ = now + std::chrono::seconds(30);
  }
private:
  Clock::time_point nextRefresh_{};
};

} // namespace t3k
