#pragma once

#include "Catalog.hpp"
#include "CatalogRefreshPolicy.hpp"

#include <pulp/runtime/url.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

namespace t3k {

struct CatalogGrant {
  std::string access;
  std::string refresh;
  std::chrono::system_clock::time_point expires{};
};

// Where a sign-in outlives the process. Other processes can use the same
// store. Calls can come from any thread. Only one of them writes at a time, but
// a read can overlap with anything.
class CatalogStore {
public:
  enum class Read { found, empty, unavailable };
  enum class Write { done, changed, failed };

  virtual ~CatalogStore() = default;

  // True only if read() can never open a system dialog. Otherwise it is called
  // for an explicit catalog action and nothing else.
  virtual bool readsSilently() const = 0;
  // An optional metadata-only check. Never request a password or show UI.
  // A matching entry does not establish an authenticated session.
  virtual Read savedSignInHint() const { return Read::unavailable; }
  virtual Read read(CatalogGrant& grant) = 0;
  virtual bool write(const CatalogGrant& grant) = 0;
  virtual bool erase() = 0;
  // Writes `next`, or erases when it is null, only while the store still holds
  // the refresh token `expected`. Used only if readsSilently().
  virtual Write replace(std::string_view expected, const CatalogGrant* next) = 0;
};

// The token endpoint's answer. Any text it carries stays out of the interface.
struct CatalogTokenReply {
  explicit CatalogTokenReply(const pulp::runtime::HttpResponse& response);

  // False unless the server issued a usable access token.
  bool granted() const { return !grant.access.empty(); }

  CatalogGrant grant;
  std::string error;
};

// The TONE3000 sign-in shared by every editor of one loaded plug-in module.
// A host that loads two formats has one session for each; they meet in the
// store. Requests and writes finish even if the editor that caused them closes,
// because the server may already have replaced the refresh token.
class CatalogSession {
public:
  using Request = std::function<pulp::runtime::HttpResponse(std::string_view route, std::string form)>;

  // Whether this Mac has a saved sign-in, whatever tokens are loaded.
  enum class Account { checking, none, saved };

  struct View {
    std::string access;
    std::string status;
    // Also true while the server cannot be reached and `access` is empty.
    bool signedIn = false;
    bool refreshing = false;
    std::uint64_t revision = 0;
    Account account = Account::checking;
  };

  CatalogSession(std::shared_ptr<CatalogStore> store, Request request, std::string clientId);

  bool restoresSilently() const { return store_->readsSilently(); }
  View view() const;
  std::uint64_t revision() const;

  // These return at once and leave the work to a background thread.
  void checkSavedSignIn();
  void restore();
  void renewWhenDue();

  // An editor finished a device sign-in. False if it could not be saved, which
  // leaves nobody signed in: a restart must not bring back the old account.
  bool accept(CatalogGrant grant);
  // False if the saved sign-in could not be erased.
  bool signOut();

  // Returns a usable access token, renewing it first if it has expired or is
  // the `rejected` one. Empty when signed out or unreachable. Blocks, so it is
  // for worker threads.
  std::string token(std::string_view rejected = {});

private:
  struct State {
    CatalogGrant grant;
    std::string saved;  // the refresh token this session last saw in the store
    std::string status;
    std::uint64_t account = 0;  // changes at every sign-in and sign-out
    std::uint64_t revision = 0;
    int working = 0;
    bool signedOut = false;
    bool checkedHint = false;
    bool answered = false;  // `hint` is known, or cannot be found out
    CatalogStore::Read hint = CatalogStore::Read::unavailable;
    std::chrono::steady_clock::time_point nextRenewal{};
  };
  enum class Saved { same, changed };

  bool submit(const char* name, std::function<void()> work);
  void load();
  void answerHint(CatalogStore::Read hint);
  Saved syncWithStore(const State& seen);
  bool commit(const State& seen, CatalogGrant next);
  void end(std::uint64_t account, std::string_view status);
  void defer(std::uint64_t account);
  State snapshot() const;

  const std::shared_ptr<CatalogStore> store_;
  const Request request_;
  const std::string clientId_;

  mutable std::mutex stateMutex_;  // never held during a store or network call
  State state_;
  std::mutex storeMutex_;  // for writes; taken before stateMutex_
  std::mutex renewalMutex_;  // taken first; one renewal at a time

  // Last, so that running work ends before the members it uses. It has its own
  // thread because catalog requests wait for a renewal.
  pulp::runtime::BackgroundJobService jobs_;
};

inline constexpr const char* catalogUnreachable =
    "Could not reach TONE3000. You are still signed in.";

// Runs `fetch(token)` on a worker thread. If the server refuses the token, it
// renews it and tries once more. `needsSignIn` in the result means that the
// session has ended, not that one request was refused.
template <typename Fetch>
auto withCatalogToken(CatalogSession& session, Fetch fetch) {
  const auto unreachable = [] {
    decltype(fetch(std::string{})) result;
    result.error = catalogUnreachable;
    return result;
  };
  const auto token = session.token();
  if (token.empty() && session.view().signedIn) return unreachable();
  auto result = fetch(token);
  if (!result.needsSignIn) return result;
  const auto renewed = session.token(token);
  if (renewed.empty()) return session.view().signedIn ? unreachable() : result;
  result = fetch(renewed);
  if (result.needsSignIn) {
    result.needsSignIn = false;
    result.error = "TONE3000 refused the request. Sign out and sign in again.";
  }
  return result;
}

// This module's session, on the platform's store. Tests never call it.
std::shared_ptr<CatalogSession> catalogSession();

} // namespace t3k
