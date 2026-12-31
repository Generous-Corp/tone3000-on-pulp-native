#include "CatalogSignIn.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <optional>
#include <semaphore>
#include <thread>
#include <vector>

namespace {
using namespace std::chrono_literals;
using t3k::CatalogGrant;
using t3k::CatalogSession;
using t3k::CatalogSignIn;
using t3k::CatalogStore;
using Activity = t3k::CatalogRefreshPolicy::Activity;
using pulp::runtime::HttpResponse;

void require(bool ok, const char* why) {
  if (ok) return;
  std::fprintf(stderr, "FAIL: %s\n", why);
  std::_Exit(1);
}

CatalogGrant grant(std::string access, std::string refresh, std::chrono::seconds left = 1h) {
  return {std::move(access), std::move(refresh), std::chrono::system_clock::now() + left};
}

// What several processes would share.
struct Store final : CatalogStore {
  std::mutex mutex;
  std::optional<CatalogGrant> saved;
  bool silent = true, locked = false, failsToSave = false, failsToErase = false;
  int reads = 0, erases = 0;
  std::function<void()> whileSaving = [] {}, whileReading = [] {};
  std::function<Read()> probe = [] { return Read::unavailable; };

  bool readsSilently() const override { return silent; }
  Read savedSignInHint() const override { return probe(); }
  Read read(CatalogGrant& out) override {
    auto result = Read::empty;
    {
      std::lock_guard lock(mutex);
      ++reads;
      if (saved) out = *saved, result = Read::found;
    }
    whileReading();
    return locked ? Read::unavailable : result;
  }
  bool write(const CatalogGrant& next) override {
    std::lock_guard lock(mutex);
    if (!failsToSave) saved = next;
    return !failsToSave;
  }
  bool erase() override {
    std::lock_guard lock(mutex);
    ++erases;
    if (!failsToErase) saved.reset();
    return !failsToErase;
  }
  Write replace(std::string_view expected, const CatalogGrant* next) override {
    std::lock_guard lock(mutex);
    require(silent, "a store that can prompt was asked to compare");
    if (!saved || saved->refresh != expected) return Write::changed;
    whileSaving();
    if (failsToSave) return Write::failed;
    if (next) saved = *next;
    else saved.reset();
    return Write::done;
  }
  std::string refresh() {
    std::lock_guard lock(mutex);
    return saved ? saved->refresh : "";
  }
  void set(std::optional<CatalogGrant> next) {
    std::lock_guard lock(mutex);
    saved = std::move(next);
  }
};

// Replaces the refresh token at every use and refuses the old one.
struct Server {
  std::mutex mutex;
  std::string current = "r1";
  int serial = 1;
  std::atomic<int> requests{0};
  std::atomic<bool> offline{false}, held{false};
  std::counting_semaphore<8> entered{0}, release{0};

  HttpResponse answer(std::string_view route, const std::string& form) {
    require(route == "/api/v1/oauth/token" && form.ends_with("&client_id=offline-test"), "unexpected request");
    ++requests;
    HttpResponse response;
    {
      std::lock_guard lock(mutex);
      if (offline) response = {.body = R"({"error":"invalid_grant"})", .error = "unreachable"};
      else if (form != "grant_type=refresh_token&refresh_token=" + current + "&client_id=offline-test")
        response = {.status_code = 400, .body = R"({"error":"invalid_grant"})"};
      else {
        const auto next = std::to_string(++serial);
        current = "r" + next;
        response = {.status_code = 200, .body = R"({"access_token":"a)" + next +
                    R"(","refresh_token":"r)" + next + R"(","expires_in":3600})"};
      }
    }
    if (held) {
      entered.release();
      require(release.try_acquire_for(10s), "a held request was never released");
    }
    return response;
  }
};

struct Process {
  std::shared_ptr<Store> store;
  std::shared_ptr<Server> server;
  std::shared_ptr<CatalogSession> session = std::make_shared<CatalogSession>(
      store, [server = server](std::string_view route, std::string form) { return server->answer(route, form); },
      "offline-test");
};

void settle(CatalogSession& session) {
  const auto deadline = std::chrono::steady_clock::now() + 10s;
  while (session.view().refreshing) {
    require(std::chrono::steady_clock::now() < deadline, "the session never settled");
    std::this_thread::sleep_for(1ms);
  }
}

struct Fixture {
  std::shared_ptr<Store> store = std::make_shared<Store>();
  std::shared_ptr<Server> server = std::make_shared<Server>();
  Process open() const { return {store, server}; }
};

void logoutBeatsRenewal() {
  for (const bool silent : {true, false}) {
    Fixture f;
    f.store->silent = silent;
    f.store->saved = grant("", "r1");
    f.server->held = true;
    auto host = f.open();
    host.session->restore();
    require(f.server->entered.try_acquire_for(10s), "the renewal never started");
    require(host.session->signOut(), "logout failed");
    f.server->release.release();
    settle(*host.session);
    require(host.session->view().access.empty() && f.store->refresh().empty(),
            "a running renewal brought the sign-in back");
  }

  // Logout while the renewed sign-in is being saved.
  Fixture f;
  f.store->saved = grant("a1", "r1");
  auto host = f.open();
  host.session->restore();
  settle(*host.session);
  std::thread logout;
  f.store->whileSaving = [&] {
    logout = std::thread([&] { (void)host.session->signOut(); });
    while (!host.session->view().access.empty()) std::this_thread::sleep_for(1ms);
  };
  (void)host.session->token("a1");
  logout.join();
  require(host.session->view().access.empty() && f.store->refresh().empty(),
          "a renewal being saved survived the logout");
}

void oneRenewalAtATime() {
  Fixture f;
  f.store->saved = grant("a1", "r1");
  auto host = f.open();
  host.session->restore();
  settle(*host.session);
  std::string first, second;
  f.server->held = true;
  std::thread one([&] { first = host.session->token("a1"); });
  require(f.server->entered.try_acquire_for(10s), "the renewal never started");
  std::thread two([&] { second = host.session->token("a1"); });
  f.server->held = false;
  f.server->release.release();
  one.join();
  two.join();
  require(first == "a2" && second == "a2" && f.server->requests == 1, "two refused requests renewed twice");
  require(host.session->token("a1") == "a2" && host.session->view().access == "a2" && f.server->requests == 1,
          "a late refusal of an old token cost the new one");
}

void processesShareTheStore() {
  Fixture f;
  f.store->saved = grant("a1", "r1");
  auto one = f.open(), two = f.open();
  one.session->restore();
  two.session->restore();
  settle(*one.session);
  settle(*two.session);
  require(one.session->token("a1") == "a2", "renewal failed");
  require(two.session->token("a1") == "a2" && f.server->requests == 1,
          "a process ignored the newer sign-in in the store");

  // The newer token arrives only while our request with the old one is out.
  f.server->held = true;
  std::string renewed;
  std::thread late([&] { renewed = two.session->token("a2"); });
  require(f.server->entered.try_acquire_for(10s), "the renewal never started");
  f.server->held = false;
  {
    std::lock_guard lock(f.server->mutex);
    f.server->current = "r7";
  }
  f.store->set(grant("a7", "r7"));
  f.server->release.release();
  late.join();
  require(renewed == "a7" && f.store->refresh() == "r7", "our late result replaced another process's sign-in");

  // Refused, although another process has saved a good token meanwhile.
  f.server->current = "r8";
  f.server->held = true;
  std::thread refused([&] { renewed = two.session->token("a7"); });
  require(f.server->entered.try_acquire_for(10s), "the renewal never started");
  f.server->held = false;
  f.store->set(grant("a8", "r8"));
  f.server->release.release();
  refused.join();
  require(renewed == "a8" && f.store->refresh() == "r8", "a refusal was final although the store had a newer token");

  // Logout elsewhere during a renewal here.
  f.server->held = true;
  std::thread out([&] { renewed = two.session->token("a8"); });
  require(f.server->entered.try_acquire_for(10s), "the renewal never started");
  f.store->set({});
  f.server->release.release();
  out.join();
  require(renewed.empty() && !f.store->saved && two.session->view().access.empty(),
          "a renewal undid the logout of another process");
}

void rejectionAndNetwork() {
  Fixture f;
  f.store->saved = grant("", "r1");
  f.server->offline = true;
  auto host = f.open();
  CatalogSignIn editor(host.session);
  host.session->restore();
  settle(*host.session);
  editor.update(t3k::CatalogRefreshPolicy::Activity::idle);
  require(editor.accountLabel() == "Sign Out" && editor.signedIn() && host.session->view().access.empty(),
          "a saved account did not offer Sign Out while offline");
  for (int frame = 0; frame < 3; ++frame) {
    host.session->renewWhenDue();
    settle(*host.session);
  }
  require(f.server->requests == 1 && f.store->refresh() == "r1" && host.session->view().signedIn,
          "a network failure lost the sign-in or was retried on every frame");
  f.server->offline = false;
  require(host.session->token() == "a2", "the sign-in did not work again once online");
  editor.update(t3k::CatalogRefreshPolicy::Activity::idle);
  require(editor.accountLabel() == "Sign Out", "a restored account did not offer Sign Out");

  f.store->failsToSave = true;
  require(host.session->token("a2") == "a3" && f.store->refresh() == "r2" && host.session->view().status ==
              "Signed in, but could not save TONE3000 sign-in", "a failed save ended or hid the session");
  f.store->failsToSave = false;
  require(host.session->token("a3") == "a4" && f.store->refresh() == "r4", "a later save did not catch up");

  f.server->current = "gone";
  require(host.session->token("a4").empty() && !f.store->saved && host.session->view().access.empty(),
          "a refused sign-in was kept");
  editor.update(t3k::CatalogRefreshPolicy::Activity::idle);
  require(editor.accountLabel() == "Sign In", "a refused account did not offer Sign In");
}

struct Reply {
  std::string error;
  bool needsSignIn = false;
};

void requestsRetryOnce() {
  Fixture f;
  f.store->saved = grant("a1", "r1");
  auto host = f.open();
  std::vector<std::string> used;
  std::string accepted = "a2", answer;
  const auto fetch = [&](const std::string& token) {
    used.push_back(token);
    return token == accepted ? Reply{answer} : Reply{"refused", true};
  };
  const auto run = [&] {
    used.clear();
    return withCatalogToken(*host.session, fetch);
  };
  accepted.clear();
  require(run().error.empty() && used == std::vector<std::string>{""}, "a signed-out request was not sent once");
  accepted = "a2";
  require(run().needsSignIn && used == std::vector<std::string>{""} && f.server->requests == 0,
          "a refused signed-out request was tried again");
  accepted = "a2";
  host.session->restore();
  settle(*host.session);
  auto reply = run();
  require(reply.error.empty() && used == std::vector<std::string>{"a1", "a2"} && f.server->requests == 1,
          "a refused token was not renewed for one more try");
  answer = "no such tone";
  reply = run();
  require(reply.error == answer && used == std::vector<std::string>{"a2"} && f.server->requests == 1,
          "an error other than a refusal was tried again");
  accepted = "none";
  reply = run();
  require(!reply.needsSignIn && reply.error.starts_with("TONE3000 refused the request.") && used.size() == 2 && host.session->view().signedIn,
          "a second refusal was retried again or ended the session");

  f.server->offline = true;
  reply = run();
  require(!reply.needsSignIn && reply.error == t3k::catalogUnreachable && used.size() == 1 &&
              host.session->view().signedIn && f.store->saved, "being offline ended the session");
  f.store->set(grant("", "r3", -1s));
  auto offline = f.open();
  offline.session->restore();
  settle(*offline.session);
  used.clear();
  reply = withCatalogToken(*offline.session, fetch);
  require(used.empty() && reply.error == t3k::catalogUnreachable && offline.session->view().signedIn,
          "a request went out without its token");
  f.server->offline = false;

  f.server->current = "gone";
  reply = run();
  require(reply.needsSignIn && used.size() == 1 && !host.session->view().signedIn && !f.store->saved,
          "a refused sign-in was not reported");
}

void newSignIn() {
  Fixture f;
  auto host = f.open();
  require(host.session->accept(grant("a1", "r1")) && host.session->view().access == "a1" &&
              f.store->refresh() == "r1", "a new sign-in was not used and saved");
  require(host.session->accept(grant("b1", "")) && !f.store->saved && host.session->view().access == "b1",
          "a sign-in without a refresh token kept the previous account");
  require(host.session->token("b1").empty() && host.session->view().access.empty(),
          "a refused sign-in without a refresh token was kept");
  f.store->failsToSave = true;
  require(!host.session->accept(grant("c1", "r1")) && host.session->view().access.empty(),
          "a sign-in that could not be saved was kept");
}

void restoreAndLogout() {
  Fixture f;
  f.store->saved = grant("a1", "r1");
  auto host = f.open();
  host.session->restore();
  host.session->restore();
  settle(*host.session);
  require(host.session->view().access == "a1" && f.store->reads == 1 && f.server->requests == 0,
          "a saved, unexpired sign-in was not used at once");
  f.store->failsToErase = true;
  require(!host.session->signOut() && host.session->view().access.empty(), "a failed erase kept the session");
  host.session->restore();
  require(!host.session->view().refreshing, "the session came back by itself after logout");

  // A store that can open a dialog is read only when asked, not after a refusal.
  Fixture prompting;
  prompting.store->silent = false;
  prompting.store->saved = grant("", "r1");
  auto other = prompting.open();
  other.session->renewWhenDue();
  require(prompting.store->reads == 0, "an idle session read a store that can open a dialog");
  other.session->restore();
  settle(*other.session);
  require(prompting.store->reads == 1 && prompting.store->refresh() == "r2", "the sign-in was not restored");
  prompting.server->current = "r9";
  prompting.store->set(grant("", "r9"));
  require(other.session->token("a2").empty() && prompting.store->reads == 1 && prompting.store->erases == 0 &&
              prompting.store->refresh() == "r9", "a refusal read or erased a store that can open a dialog");
}

void expiry() {
  Fixture f;
  f.store->saved = grant("old", "r1", -1s);
  auto host = f.open();
  host.session->restore();
  settle(*host.session);
  require(host.session->view().access == "a2" && f.store->refresh() == "r2", "an expired sign-in was not renewed");
}

void unusualReplies() {
  const auto reply = [](int status, std::string body) {
    return t3k::CatalogTokenReply({.status_code = status, .body = std::move(body)});
  };
  require(!reply(200, "[]").granted() && !reply(200, R"({"access_token":7})").granted() &&
              !reply(200, R"({"access_token":"bad value"})").granted() &&
              !reply(500, R"({"access_token":"a"})").granted() && reply(503, "<html>").error.empty(),
          "an unusable reply was accepted");
  const auto odd = reply(200, R"({"access_token":"a","refresh_token":"bad value","expires_in":-5})");
  require(odd.granted() && odd.grant.refresh.empty(), "an unusable refresh token was accepted");
}
void editorsOpenSignedIn() {
  Fixture f;
  f.store->saved = grant("a1", "r1");
  auto host = f.open();
  CatalogSignIn first(host.session), second(host.session);
  require(first.update(Activity::idle), "opening the editor did not look for a sign-in");
  settle(*host.session);
  first.update(Activity::idle);
  second.update(Activity::idle);
  require(first.signedIn() && second.signedIn() && host.session->view().access == "a1" && f.store->reads == 1 &&
              f.server->requests == 0, "a saved, unexpired sign-in was not used at once by both editors");

  f.store->set(grant("old", "r1", -1s));
  auto later = f.open();
  CatalogSignIn editor(later.session);
  editor.update(Activity::idle);
  settle(*later.session);
  editor.update(Activity::idle);
  require(editor.signedIn() && later.session->view().access == "a2" && f.store->refresh() == "r2" && f.server->requests == 1,
          "an expired sign-in was not renewed and saved");
}

void editorsPromptOnlyOnAction() {
  Fixture f;
  f.store->silent = false;
  f.store->saved = grant("", "r1");
  auto host = f.open();
  CatalogSignIn editor(host.session);
  for (int frame = 0; frame < 100; ++frame) editor.update(Activity::idle);
  require(f.store->reads == 0, "an idle editor read a store that can open a dialog");
  editor.update(Activity::catalogAction);
  settle(*host.session);
  require(f.store->reads == 1 && f.store->refresh() == "r2", "a catalog action did not restore the sign-in");

  // Another process has renewed since. This session cannot find out by reading.
  f.server->current = "r9";
  f.store->set(grant("", "r9"));
  editor.update(Activity::idle);
  (void)host.session->token("a2");
  require(host.session->view().access.empty() && f.store->reads == 1 && f.store->erases == 0 &&
              f.store->refresh() == "r9", "a rejection read or erased a store that can open a dialog");
}

void logoutReachesEveryEditor() {
  Fixture f;
  f.store->saved = grant("a1", "r1");
  auto host = f.open();
  CatalogSignIn first(host.session), second(host.session);
  first.update(Activity::idle);
  settle(*host.session);
  first.update(Activity::idle);
  second.update(Activity::idle);
  require(first.signOut() && second.update(Activity::idle) && !second.signedIn() &&
              !f.store->saved, "another editor kept the sign-in after logout");
  CatalogSignIn third(host.session);
  for (int frame = 0; frame < 100; ++frame) third.update(Activity::catalogAction);
  require(!host.session->view().refreshing && !third.signedIn(), "an editor signed in again by itself");

  f.store->failsToErase = true;
  f.store->saved = grant("a1", "r1");
  auto stubborn = f.open();
  CatalogSignIn editor(stubborn.session);
  editor.update(Activity::idle);
  settle(*stubborn.session);
  require(!editor.signOut(), "a failed erase was reported as success");
  CatalogSignIn next(stubborn.session);
  next.update(Activity::idle);
  require(!next.refreshing() && !next.signedIn(), "a failed erase let the next editor sign in");
}

void renewalOutlivesEditor() {
  Fixture f;
  f.store->saved = grant("", "r1");
  f.server->held = true;
  auto host = f.open();
  {
    CatalogSignIn editor(host.session);
    editor.update(Activity::idle);
    require(f.server->entered.try_acquire_for(10s), "the renewal never started");
  }
  f.server->release.release();
  settle(*host.session);
  require(f.store->refresh() == "r2", "closing the editor lost the replaced refresh token");
}

void newSignInReachesEveryEditor() {
  Fixture f;
  auto host = f.open();
  CatalogSignIn other(host.session);
  other.update(Activity::idle);
  settle(*host.session);
  other.update(Activity::idle);
  require(host.session->accept(grant("a1", "r1")) && other.update(Activity::idle) && other.signedIn(),
          "a new sign-in did not reach the other editor");
}

// The device sign-in endpoints. Each test sets what they answer.
std::atomic<int> codesIssued{0}, polls{0};
std::atomic<int> codeLifetime{60};
std::atomic<bool> approved{false};

HttpResponse deviceServer(pulp::runtime::BackgroundJobContext&, std::string_view route, std::string,
                          std::string_view) {
  if (route == "/api/v1/oauth/device_authorization")
    return {.status_code = 200, .body = R"({"device_code":"d","user_code":"CODE-)" +
            std::to_string(++codesIssued) + R"(","verification_uri":"https://www.tone3000.com/activate",)" +
            R"("interval":1,"expires_in":)" + std::to_string(codeLifetime) + "}"};
  ++polls;
  if (!approved) return {.status_code = 400, .body = R"({"error":"authorization_pending"})"};
  return {.status_code = 200, .body = R"({"access_token":"d1","refresh_token":"r1","expires_in":3600})"};
}

template <class Done>
void updateUntil(CatalogSignIn& editor, Done done, const char* why) {
  const auto limit = std::chrono::steady_clock::now() + 10s;
  while (!done()) {
    require(std::chrono::steady_clock::now() < limit, why);
    std::this_thread::sleep_for(1ms);
    editor.update(Activity::idle);
  }
}

void showCode(CatalogSignIn& editor) {
  editor.start();
  updateUntil(editor, [&] { return !editor.code.empty(); }, "no sign-in code appeared");
}

void savedSignInIsOnlyAHint() {
  const auto ui = std::this_thread::get_id();
  std::atomic<int> checks{0};
  std::binary_semaphore entered{0}, release{0};
  Fixture f;
  f.store->silent = false;
  f.store->saved = grant("", "r1");
  f.store->probe = [&] {
    require(std::this_thread::get_id() != ui, "account hint blocked the editor");
    require(++checks == 1, "duplicate account hint lookup");
    entered.release();
    require(release.try_acquire_for(10s), "account hint was never released");
    return CatalogStore::Read::found;
  };
  auto host = f.open();
  CatalogSignIn first(host.session), other(host.session);
  first.update(Activity::idle);
  require(entered.try_acquire_for(10s), "account hint did not start");
  other.update(Activity::idle);
  require(first.accountLabel().empty() && other.accountLabel().empty() &&
              !first.refreshing() && !other.refreshing(), "a pending hint claimed sign-in or started restore");
  release.release();
  updateUntil(first, [&] { return !first.accountLabel().empty(); }, "account hint did not complete");
  require(first.accountLabel() == "Sign Out", "a saved sign-in did not offer Sign Out");
  for (int i = 0; i < 100; ++i) other.update(Activity::idle);
  require(other.accountLabel() == "Sign Out" && !first.signedIn() && !other.signedIn() &&
              checks == 1 && f.store->reads == 0 && f.server->requests == 0 && f.store->refresh() == "r1",
          "metadata triggered a password read, authenticated a session or renewed on idle");
  f.server->held = true;
  t3k::CatalogLoginIntent login;
  login.request();
  first.update(Activity::catalogAction);
  require(f.server->entered.try_acquire_for(10s), "the hint consumed the catalog action");
  other.update(Activity::catalogAction);
  require(first.accountLabel() == "Sign Out" && other.accountLabel() == "Sign Out" &&
              !login.take(first.refreshing(), first.signedIn()), "the account action changed during the restore");
  f.server->release.release();
  settle(*host.session);
  first.update(Activity::idle);
  other.update(Activity::idle);
  require(first.accountLabel() == "Sign Out" && other.accountLabel() == "Sign Out" &&
              f.store->reads == 1 && f.server->requests == 1 && f.store->refresh() == "r2",
          "catalog entry did not restore exactly once");
  require(!login.take(first.refreshing(), first.signedIn()), "a restored account still asked for a new sign-in");
  require(first.signOut() && other.update(Activity::idle) && other.accountLabel() == "Sign In",
          "a saved sign-in hint survived logout");
}

void signOutBeforeAToken() {
  for (const bool restoring : {false, true}) {
    std::binary_semaphore entered{0}, release{0};
    Fixture f;
    f.store->silent = false;
    f.store->saved = grant("", "r1");
    f.store->probe = [] { return CatalogStore::Read::found; };
    f.store->whileReading = [&] {
      entered.release();
      require(release.try_acquire_for(10s), "a held read was never released");
    };
    auto host = f.open();
    CatalogSignIn editor(host.session);
    updateUntil(editor, [&] { return editor.accountLabel() == "Sign Out"; }, "no saved sign-in was found");
    if (restoring) {
      editor.update(Activity::catalogAction);
      require(entered.try_acquire_for(10s), "the restore never started");
    }
    require(editor.signOut() && editor.accountLabel() == "Sign In" && f.store->refresh().empty(),
            "Sign Out before a token was loaded kept the saved sign-in");
    release.release();
    settle(*host.session);
    editor.update(Activity::catalogAction);
    require(!editor.refreshing() && !editor.signedIn() && editor.accountLabel() == "Sign In" &&
                f.store->reads == (restoring ? 1 : 0) && f.server->requests == 0,
            "a late restore signed the user in again");
  }
}

void savedButUnusable() {
  for (const bool locked : {true, false}) {
    Fixture f;
    f.store->silent = false;
    f.store->locked = locked;
    f.store->saved = grant("", "old");  // which the server refuses
    f.store->probe = [] { return CatalogStore::Read::found; };
    auto host = f.open();
    CatalogSignIn editor(host.session);
    updateUntil(editor, [&] { return editor.accountLabel() == "Sign Out"; }, "no saved sign-in was found");
    editor.update(Activity::catalogAction);
    settle(*host.session);
    editor.update(Activity::idle);
    require(!editor.signedIn() && editor.accountLabel() == (locked ? "Sign Out" : "Sign In"),
            "an unreadable sign-in was hidden or a refused one was kept");
  }
}

void hintRacesAndFailures() {
  {
    Fixture f;
    f.store->silent = false;
    f.store->saved = grant("", "r1");
    f.store->probe = []() -> CatalogStore::Read { throw 1; };
    auto host = f.open();
    CatalogSignIn editor(host.session);
    updateUntil(editor, [&] { return editor.accountLabel() == "Sign In"; }, "a failed check left no account action");
    editor.update(Activity::catalogAction);
    settle(*host.session);
    editor.update(Activity::idle);
    require(editor.signedIn() && editor.accountLabel() == "Sign Out", "a failed check blocked the restore");
  }
  {
    Fixture f;
    f.store->silent = false;
    f.store->probe = [] { return CatalogStore::Read::empty; };
    auto host = f.open();
    CatalogSignIn editor(host.session);
    updateUntil(editor, [&] { return editor.accountLabel() == "Sign In"; }, "missing item did not offer Sign In");
    require(f.store->reads == 0 && f.server->requests == 0, "a missing item triggered authentication");
  }
  for (const bool fail : {true, false}) {
    std::binary_semaphore entered{0}, release{0};
    std::atomic<bool> probeDone{false};
    Fixture f;
    f.store->silent = false;
    f.store->probe = [&] {
      entered.release();
      require(release.try_acquire_for(10s), "racing account hint was never released");
      probeDone = true;
      if (fail) throw 1;
      return CatalogStore::Read::found;
    };
    auto host = f.open();
    CatalogSignIn editor(host.session);
    editor.update(Activity::idle);
    require(entered.try_acquire_for(10s), "racing account hint did not start");
    editor.update(Activity::catalogAction);
    release.release();
    settle(*host.session);
    updateUntil(editor, [&] { return probeDone.load(); }, "racing account hint did not complete");
    editor.update(Activity::idle);
    require(editor.accountLabel() == "Sign In" && !editor.signedIn() && f.store->reads == 1 &&
                f.server->requests == 0, "late or failed account hint hid the explicit lookup result");
  }
}

void deviceSignIn() {
  approved = true;
  for (const bool saves : {true, false}) {
    Fixture f;
    f.store->failsToSave = !saves;
    auto host = f.open();
    CatalogSignIn editor(host.session, deviceServer);
    showCode(editor);
    const int before = polls;
    updateUntil(editor, [&] { return editor.code.empty(); }, "an approved code stayed on screen");
    require(editor.signedIn() == saves && host.session->view().access == (saves ? "d1" : "") && f.store->refresh() == (saves ? "r1" : ""),
            "the finished sign-in was not shown and saved at once");
    require(t3k::CatalogLoginIntent::canRetry(editor, true) == !saves, "Login was offered while signed in");
    require(editor.status == (saves ? "Signed in to TONE3000" : "Could not finish TONE3000 sign-in"),
            "the finished sign-in has the wrong status");
    std::this_thread::sleep_for(1100ms);
    editor.update(Activity::idle);
    require(polls == before + 1 && !editor.requesting(), "a used code was sent again");
  }
  approved = false;
}

void deviceCodeEnds() {
  Fixture f;
  auto host = f.open();
  CatalogSignIn editor(host.session, deviceServer), other(host.session);

  showCode(editor);
  const auto older = editor.code;
  editor.start();
  require(editor.code.empty() && editor.requesting(), "a new sign-in kept the older code");
  updateUntil(editor, [&] { return !editor.code.empty(); }, "no second code appeared");
  require(editor.code != older, "a new sign-in showed the older code");

  require(other.signOut(), "logout failed");
  editor.update(Activity::idle);
  require(!editor.code.empty() && editor.status == "Enter this code on TONE3000",
          "a change in the session hid the instructions for the code");
  require(editor.signOut() && editor.code.empty() && editor.status == "Signed out",
          "logout kept this editor's code");

  showCode(editor);
  require(host.session->accept(grant("a1", "r1")) && editor.update(Activity::idle) && editor.code.empty() &&
              editor.signedIn(), "a sign-in in another editor left the code on screen");
  require(editor.signOut() && !editor.signedIn(), "logout showed only at the next frame");

  codeLifetime = 1;
  showCode(editor);
  updateUntil(editor, [&] { return editor.code.empty(); }, "an expired code stayed on screen");
  require(editor.status == "Sign-in code expired", "an expired code was not explained");
  codeLifetime = 60;
}

void loginReplacesRestore() {
  Fixture f;
  f.store->silent = false;
  f.store->saved = grant("", "r1");
  auto host = f.open();
  CatalogSignIn editor(host.session, deviceServer);
  showCode(editor);
  editor.update(Activity::catalogAction);
  settle(*host.session);
  require(f.store->reads == 0 && !editor.code.empty(), "Login still looked for the older sign-in");
}

void editorsRenewByThemselves() {
  Fixture f;
  auto host = f.open();
  CatalogSignIn editor(host.session);
  require(host.session->accept(grant("", "r1")), "the sign-in was not saved");
  editor.update(Activity::idle);
  settle(*host.session);
  require(host.session->view().access == "a2" && f.server->requests == 1, "an open editor did not renew the token");
}

void closingEndsTheRequest() {
  static std::binary_semaphore started{0}, cancelled{0};
  Fixture f;
  auto host = f.open();
  {
    CatalogSignIn editor(host.session, [](pulp::runtime::BackgroundJobContext& job, std::string_view, std::string,
                                          std::string_view) -> HttpResponse {
      started.release();
      const auto limit = std::chrono::steady_clock::now() + 5s;
      while (!job.is_cancelled() && std::chrono::steady_clock::now() < limit) std::this_thread::sleep_for(1ms);
      if (job.is_cancelled()) cancelled.release();
      return {.error = "ended"};
    });
    editor.start();
    require(started.try_acquire_for(10s), "the request never started");
  }
  require(cancelled.try_acquire_for(6s), "closing the editor did not end its request");
}
} // namespace

void checkCatalogSession() {
  restoreAndLogout();
  expiry();
  logoutBeatsRenewal();
  oneRenewalAtATime();
  processesShareTheStore();
  rejectionAndNetwork();
  requestsRetryOnce();
  newSignIn();
  unusualReplies();
  editorsOpenSignedIn();
  editorsPromptOnlyOnAction();
  savedSignInIsOnlyAHint();
  signOutBeforeAToken();
  savedButUnusable();
  hintRacesAndFailures();
  logoutReachesEveryEditor();
  renewalOutlivesEditor();
  newSignInReachesEveryEditor();
  deviceSignIn();
  deviceCodeEnds();
  loginReplacesRestore();
  editorsRenewByThemselves();
  closingEndsTheRequest();
  std::puts("PASS: shared sign-in session");
}
