#include "CatalogSession.hpp"

namespace t3k {

namespace {
constexpr int maxRenewals = 3;
// A token this close to its end could expire on the way to the server.
constexpr auto expiryMargin = std::chrono::seconds(30);
} // namespace

CatalogTokenReply::CatalogTokenReply(const pulp::runtime::HttpResponse& response) {
  // A transport failure may leave part of a reply. It must not look like a
  // verdict from the server.
  if (!response.error.empty()) return;
  const auto reply = nlohmann::json::parse(response.body, nullptr, false);
  if (!reply.is_object()) return;
  const auto text = [&reply](const char* key) {
    const auto field = reply.find(key);
    return field != reply.end() && field->is_string() ? field->get<std::string>() : std::string{};
  };
  error = text("error");
  if (!response.ok() || !CatalogRefreshPolicy::validToken(text("access_token"))) return;
  grant.access = text("access_token");
  if (CatalogRefreshPolicy::validToken(text("refresh_token"))) grant.refresh = text("refresh_token");
  const auto lifetime = reply.find("expires_in");
  const auto seconds = lifetime != reply.end() && lifetime->is_number_integer()
      ? std::clamp(lifetime->get<std::int64_t>(), std::int64_t{1}, std::int64_t{86400})
      : std::int64_t{3600};
  grant.expires = std::chrono::system_clock::now() + std::chrono::seconds(seconds);
}

CatalogSession::CatalogSession(std::shared_ptr<CatalogStore> store, Request request, std::string clientId)
    : store_(std::move(store)), request_(std::move(request)), clientId_(std::move(clientId)) {}

CatalogSession::State CatalogSession::snapshot() const {
  std::lock_guard lock(stateMutex_);
  return state_;
}

CatalogSession::View CatalogSession::view() const {
  std::lock_guard lock(stateMutex_);
  const auto& grant = state_.grant;
  const bool signedIn = !grant.access.empty() || !grant.refresh.empty();
  const auto account = signedIn ? Account::saved
      : !state_.answered ? Account::checking
      : state_.hint == CatalogStore::Read::found ? Account::saved : Account::none;
  return {grant.access, state_.status, signedIn, state_.working > 0, state_.revision, account};
}

std::uint64_t CatalogSession::revision() const {
  std::lock_guard lock(stateMutex_);
  return state_.revision;
}

bool CatalogSession::submit(const char* name, std::function<void()> work) {
  auto handle = submitCatalogJob(name,
      [this, work = std::move(work)](auto&) {
        try {
          work();
        } catch (...) {
          // A failing store or parser leaves the session as it was.
        }
        std::lock_guard lock(stateMutex_);
        --state_.working;
        ++state_.revision;
      },
      [this](pulp::runtime::BackgroundJobFunction job) { return jobs_.submit({}, std::move(job)); });
  if (handle.valid()) return true;
  std::lock_guard lock(stateMutex_);
  --state_.working;
  ++state_.revision;
  return false;
}

void CatalogSession::checkSavedSignIn() {
  {
    std::lock_guard lock(stateMutex_);
    if (state_.checkedHint || state_.answered || state_.working > 0) return;
    state_.checkedHint = true;
  }
  // The hint is independent of restore(). It never consumes the user's first
  // explicit catalog action, even if that action races this job.
  const auto job = submitCatalogJob("TONE3000 account menu",
      [this](auto&) {
        auto hint = CatalogStore::Read::unavailable;
        try {
          hint = store_->savedSignInHint();
        } catch (...) {
        }
        answerHint(hint);
      },
      [this](pulp::runtime::BackgroundJobFunction job) { return jobs_.submit({}, std::move(job)); });
  if (!job.valid()) answerHint(CatalogStore::Read::unavailable);
}

// A failed check counts as "nothing saved": Sign In still tries the store
// first, while Sign Out would claim an account that nobody has seen.
void CatalogSession::answerHint(CatalogStore::Read hint) {
  std::lock_guard lock(stateMutex_);
  // A running restore will know better than a failed check.
  if (state_.answered || (state_.working > 0 && hint == CatalogStore::Read::unavailable)) return;
  state_.hint = hint;
  state_.answered = true;
  ++state_.revision;
}

void CatalogSession::restore() {
  {
    std::lock_guard lock(stateMutex_);
    if (state_.working > 0 || state_.signedOut || !state_.grant.access.empty() ||
        !state_.grant.refresh.empty())
      return;
    ++state_.working;
    ++state_.revision;
    state_.status = "Restoring TONE3000 sign-in…";
  }
  if (!submit("TONE3000 saved sign-in", [this] { load(); })) {
    std::lock_guard lock(stateMutex_);
    state_.status.clear();
    state_.answered = true;
    ++state_.revision;
  }
}

void CatalogSession::load() {
  const auto seen = snapshot();
  CatalogGrant saved;
  auto result = CatalogStore::Read::unavailable;
  try {
    // Without storeMutex_: a dialog may be open, and a logout must not wait for it.
    result = store_->read(saved);
    if (result == CatalogStore::Read::found && !CatalogRefreshPolicy::validToken(saved.refresh))
      result = CatalogStore::Read::empty;
  } catch (...) {
    // An unavailable store still allows a manual sign-in.
  }
  {
    std::lock_guard lock(stateMutex_);
    if (state_.account != seen.account) return;
    state_.answered = true;
    ++state_.revision;
    // An item that could not be read is still saved if the check found it.
    if (result != CatalogStore::Read::unavailable) state_.hint = result;
    if (result != CatalogStore::Read::found) {
      state_.status.clear();
      return;
    }
    if (!CatalogRefreshPolicy::validToken(saved.access)) saved.access.clear();
    state_.saved = saved.refresh;
    state_.grant = std::move(saved);
  }
  if (!token().empty()) {
    std::lock_guard lock(stateMutex_);
    if (state_.account == seen.account && state_.status == "Restoring TONE3000 sign-in…")
      state_.status = "Signed in to TONE3000";
  }
}

void CatalogSession::renewWhenDue() {
  {
    std::lock_guard lock(stateMutex_);
    if (!state_.grant.access.empty() && std::chrono::system_clock::now() >= state_.grant.expires) {
      state_.grant.access.clear();
      state_.status = "Sign-in expired";
      ++state_.revision;
    }
    if (!state_.grant.access.empty() || state_.grant.refresh.empty() || state_.working > 0 ||
        std::chrono::steady_clock::now() < state_.nextRenewal)
      return;
    ++state_.working;
    ++state_.revision;
    state_.status = "Restoring TONE3000 sign-in…";
  }
  if (!submit("TONE3000 sign-in", [this] { token(); })) defer(snapshot().account);
}

bool CatalogSession::accept(CatalogGrant grant) {
  std::lock_guard store(storeMutex_);
  bool saved = false;
  try {
    // A grant without a refresh token ends with this process. Nothing saved may
    // bring back the previous account.
    saved = grant.refresh.empty() ? store_->erase() : store_->write(grant);
  } catch (...) {
  }
  std::lock_guard lock(stateMutex_);
  ++state_.account;
  ++state_.revision;
  state_.nextRenewal = {};
  state_.saved = saved ? grant.refresh : std::string{};
  state_.hint = CatalogStore::Read::empty;
  state_.answered = true;
  state_.grant = saved ? std::move(grant) : CatalogGrant{};
  state_.signedOut = !saved;
  state_.status = saved ? "Signed in to TONE3000" : "Could not finish TONE3000 sign-in";
  return saved;
}

bool CatalogSession::signOut() {
  {
    // First, so that a renewal still running can no longer save its result.
    std::lock_guard lock(stateMutex_);
    ++state_.account;
    state_.grant = {};
    state_.saved.clear();
    state_.hint = CatalogStore::Read::empty;
    state_.answered = true;
    state_.signedOut = true;
  }
  bool erased = false;
  {
    std::lock_guard store(storeMutex_);
    try {
      erased = store_->erase();
    } catch (...) {
    }
  }
  std::lock_guard lock(stateMutex_);
  ++state_.revision;
  state_.status = CatalogRefreshPolicy::signOutStatus(erased);
  return erased;
}

void CatalogSession::end(std::uint64_t account, std::string_view status) {
  std::lock_guard lock(stateMutex_);
  if (state_.account != account) return;
  ++state_.account;
  ++state_.revision;
  state_.grant = {};
  state_.saved.clear();
  state_.hint = CatalogStore::Read::empty;
  state_.status = status;
}

void CatalogSession::defer(std::uint64_t account) {
  std::lock_guard lock(stateMutex_);
  if (state_.account != account) return;
  ++state_.revision;
  state_.nextRenewal = std::chrono::steady_clock::now() + std::chrono::seconds(30);
  state_.status = catalogUnreachable;
}

CatalogSession::Saved CatalogSession::syncWithStore(const State& seen) {
  if (!store_->readsSilently() || seen.saved.empty()) return Saved::same;
  CatalogGrant theirs;
  std::lock_guard store(storeMutex_);
  auto found = CatalogStore::Read::unavailable;
  try {
    found = store_->read(theirs);
  } catch (...) {
  }
  if (found == CatalogStore::Read::unavailable) return Saved::same;
  if (found == CatalogStore::Read::empty) {
    end(seen.account, CatalogRefreshPolicy::signOutStatus(true));
    return Saved::changed;
  }
  if (theirs.refresh == seen.saved || !CatalogRefreshPolicy::validToken(theirs.refresh)) return Saved::same;
  if (!CatalogRefreshPolicy::validToken(theirs.access)) theirs.access.clear();
  std::lock_guard lock(stateMutex_);
  if (state_.account == seen.account) {
    ++state_.revision;
    state_.saved = theirs.refresh;
    state_.grant = std::move(theirs);
  }
  return Saved::changed;
}

// False if someone signed out or saved another token since `seen`.
bool CatalogSession::commit(const State& seen, CatalogGrant next) {
  const bool rotated = !next.refresh.empty();
  if (!rotated) next.refresh = seen.grant.refresh;
  std::lock_guard store(storeMutex_);
  if (snapshot().account != seen.account) return false;
  auto result = CatalogStore::Write::failed;
  try {
    if (store_->readsSilently())
      result = seen.saved.empty() ? CatalogStore::Write::failed : store_->replace(seen.saved, &next);
    else
      result = !rotated || store_->write(next) ? CatalogStore::Write::done : CatalogStore::Write::failed;
  } catch (...) {
  }
  if (result == CatalogStore::Write::changed) return false;
  std::lock_guard lock(stateMutex_);
  if (state_.account != seen.account) return false;
  ++state_.revision;
  if (result == CatalogStore::Write::done) state_.saved = next.refresh;
  state_.grant = std::move(next);
  state_.nextRenewal = {};
  state_.status = result == CatalogStore::Write::done ? "Signed in to TONE3000"
                                                      : "Signed in, but could not save TONE3000 sign-in";
  return true;
}

std::string CatalogSession::token(std::string_view rejected) {
  std::lock_guard turn(renewalMutex_);
  for (int renewal = 0; renewal < maxRenewals;) {
    const auto seen = snapshot();
    const auto& grant = seen.grant;
    if (!grant.access.empty() && grant.access != rejected &&
        std::chrono::system_clock::now() + expiryMargin < grant.expires)
      return grant.access;
    if (grant.refresh.empty()) {
      if (!grant.access.empty()) end(seen.account, "Sign-in expired");
      return {};
    }
    // Another process may have renewed it already, or signed out.
    if (syncWithStore(seen) == Saved::changed) {
      ++renewal;
      continue;
    }
    ++renewal;
    CatalogTokenReply reply(request_("/api/v1/oauth/token",
        "grant_type=refresh_token&refresh_token=" + pulp::runtime::form_encode(grant.refresh) +
        "&client_id=" + clientId_));
    if (reply.granted()) {
      auto access = reply.grant.access;
      if (commit(seen, std::move(reply.grant))) return access;
      continue;
    }
    if (reply.error != "invalid_grant") {
      defer(seen.account);
      return {};
    }
    // If the store has changed, the token we sent was only out of date.
    if (store_->readsSilently() && !seen.saved.empty()) {
      std::lock_guard store(storeMutex_);
      if (snapshot().account != seen.account) return {};
      try {
        if (store_->replace(seen.saved, nullptr) == CatalogStore::Write::changed) continue;
      } catch (...) {
      }
    }
    // A store that cannot be re-read keeps its token. It may be a newer one
    // from another process, and the next sign-in replaces it anyway.
    end(seen.account, "Could not restore TONE3000 sign-in");
    return {};
  }
  if (const auto now = snapshot(); !now.grant.refresh.empty()) defer(now.account);
  return {};
}

} // namespace t3k
