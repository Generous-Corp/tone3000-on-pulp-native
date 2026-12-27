#pragma once

#include <chrono>
#include <string>
#include <string_view>
#include <utility>

namespace t3k {

// A Login click can race the saved sign-in lookup. Wait for its result before
// asking for a device code and never turn an old Login click into a logout.
class CatalogLoginIntent {
public:
  constexpr void request() noexcept { pending_ = true; }
  constexpr void cancel() noexcept { pending_ = false; }
  constexpr bool take(bool refreshing, bool signedIn) noexcept {
    return !refreshing && std::exchange(pending_, false) && !signedIn;
  }
private:
  bool pending_ = false;
};

// Runs on the editor thread. A transient refresh failure must never turn the
// editor's frame clock into a token endpoint retry loop.
class CatalogRefreshPolicy {
public:
  enum class Activity { idle, catalogAction };
  enum class Storage { unchanged, write, erase };
  enum class GrantPersistenceOutcome { complete, retainSession, reject };

  // The OS may display an approval dialog. Only an explicit catalog action
  // may start the lookup, once per editor even when the user declines.
  constexpr bool beginRestore(Activity activity, bool signInEnabled) noexcept {
    return signInEnabled && activity == Activity::catalogAction &&
           std::exchange(restorePending_, false);
  }
  constexpr void discardRestore() noexcept { restorePending_ = false; }

  static constexpr std::string_view signOutStatus(bool erased) noexcept {
    return erased ? "Signed out" : "Could not clear TONE3000 sign-in";
  }

  static constexpr bool validToken(std::string_view token) noexcept {
    return !token.empty() && token.size() <= 8192 &&
           token.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-._~+/=") ==
           std::string_view::npos;
  }

  static constexpr bool persistentEraseSucceeded(bool itemFound, bool deleteSucceeded) noexcept {
    return !itemFound || deleteSucceeded;
  }

  static constexpr GrantPersistenceOutcome grantPersistenceOutcome(
      bool refreshing, Storage storage, bool persistentOperationSucceeded) noexcept {
    if (persistentOperationSucceeded || storage == Storage::unchanged)
      return GrantPersistenceOutcome::complete;
    return refreshing && storage == Storage::write ? GrantPersistenceOutcome::retainSession
                                                    : GrantPersistenceOutcome::reject;
  }

  // Only a refresh of this session may omit a replacement and retain its
  // previous token. A successful device grant can switch accounts.
  [[nodiscard]] static Storage acceptGrant(bool refreshing, std::string replacement,
                                           std::string& current) {
    if (validToken(replacement)) {
      current = std::move(replacement);
      return Storage::write;
    }
    if (refreshing) return Storage::unchanged;
    current.clear();
    return Storage::erase;
  }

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
  bool restorePending_ = true;
  Clock::time_point nextRefresh_{};
};

} // namespace t3k
