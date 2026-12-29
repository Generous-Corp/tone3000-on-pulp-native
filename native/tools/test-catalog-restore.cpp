#include "CatalogSignIn.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <semaphore>
#include <thread>

namespace {
using namespace std::chrono_literals;
using t3k::CatalogSignIn;
using Activity = t3k::CatalogRefreshPolicy::Activity;

void require(bool ok, const char* why) {
  if (ok) return;
  std::fprintf(stderr, "FAIL: %s\n", why);
  std::_Exit(1); // A failed assertion can leave the test worker deliberately parked.
}

const auto editorThread = std::this_thread::get_id();
std::binary_semaphore entered{0}, releaseRead{0};
std::atomic<int> reads{0}, requests{0};
std::atomic<int> deviceRequests{0};

std::string delayedRead() {
  require(std::this_thread::get_id() != editorThread, "saved sign-in read blocked the editor");
  ++reads;
  entered.release();
  require(releaseRead.try_acquire_for(10s), "saved sign-in read was never released");
  return "sample-saved";
}

pulp::runtime::HttpResponse offlineRequest(pulp::runtime::BackgroundJobContext&,
                                           std::string_view route, std::string form,
                                           std::string_view) {
  require(route == "/api/v1/oauth/token" &&
              form == "grant_type=refresh_token&refresh_token=sample-saved&client_id=offline-test",
          "unexpected request or duplicate Login");
  ++requests;
  // A refresh with no replacement keeps the saved value without touching storage.
  return {.status_code = 200, .body = R"({"access_token":"sample-session"})"};
}

void settle(CatalogSignIn& auth) {
  const auto deadline = std::chrono::steady_clock::now() + 10s;
  bool changed = false;
  while (auth.refreshing() && std::chrono::steady_clock::now() < deadline) {
    changed = auth.update(Activity::idle) || changed;
    std::this_thread::sleep_for(1ms);
  }
  require(changed && !auth.refreshing(), "editor never observed restore completion");
}

pulp::runtime::HttpResponse deviceFlowTransport(pulp::runtime::BackgroundJobContext&,
                                                std::string_view route, std::string form,
                                                std::string_view) {
  require(route == "/api/v1/oauth/device_authorization" || route == "/api/v1/oauth/token",
          "unexpected device-flow route");
  const auto call = ++deviceRequests;
  if (route == "/api/v1/oauth/device_authorization") {
    require(form == "client_id=offline-test", "unexpected device authorization form");
    return {.status_code = 200,
            .body = R"({"device_code":"device-123","user_code":"ABCD-1234",
                       "verification_uri":"https://www.tone3000.com/activate",
                       "interval":1,"expires_in":60})"};
  }
  require(form.find("grant_type=urn%3Aietf%3Aparams%3Aoauth%3Agrant-type%3Adevice_code") !=
              std::string::npos,
          "unexpected device poll form");
  require(call == 2, "device poll was retried before transport backoff");
  return {.status_code = 0, .body = R"({"error":"invalid_grant"})", .error = "transport failed"};
}
} // namespace

int main() {
  CatalogSignIn auth(delayedRead, offlineRequest);
  t3k::CatalogLoginIntent login;
  require(!auth.update(Activity::idle) && reads == 0, "idle triggered a read");
  require(auth.update(Activity::catalogAction) && auth.refreshing(), "catalog did not start restore");
  require(entered.try_acquire_for(10s), "reader was not started");
  login.request();
  login.request();
  require(!login.take(auth.refreshing(), false) && !login.canRetry(auth, true),
          "Login overtook the saved sign-in lookup");
  for (int frame = 0; frame < 100; ++frame)
    require(!auth.update(Activity::catalogAction) && auth.refreshing(), "duplicate read");
  {
    CatalogSignIn other(delayedRead, offlineRequest);
    require(other.update(Activity::catalogAction) && other.refreshing(),
            "second editor did not enter restore while the first was pending");
    require(!other.update(Activity::idle) && reads == 1, "unexpected overlapping OS prompts");
  } // A queued read from a closed editor must not open a second prompt.
  login.dismiss(auth);
  require(auth.refreshing(), "Back cancelled the saved sign-in lookup");
  std::binary_semaphore networkRan{0};
  auto network = t3k::catalogJobs().submit({}, [&](auto&) { networkRan.release(); });
  require(networkRan.try_acquire_for(10s), "system prompt starved catalog traffic");
  network.wait();
  login.request();
  releaseRead.release();
  settle(auth);
  require(!login.take(auth.refreshing(), !auth.accessToken.empty()) &&
              auth.accessToken == "sample-session" && reads == 1 && requests == 1,
          "saved sign-in did not win over Login");

  CatalogSignIn cancelled(delayedRead, offlineRequest);
  cancelled.update(Activity::catalogAction);
  require(entered.try_acquire_for(10s), "second editor shared the previous lookup");
  cancelled.cancel();
  releaseRead.release();
  {
    CatalogSignIn closing(delayedRead, offlineRequest);
    closing.update(Activity::catalogAction);
    require(entered.try_acquire_for(10s), "closing editor did not start a read");
    // Keep the deliberately non-cancellable read active through editor
    // destruction. The release below proves teardown itself does not wait on
    // a Keychain-style read that cannot observe the cancellation token.
  }
  releaseRead.release();
  for (auto reader : {+[] { return std::string{}; }, +[] { return std::string{"bad value"}; },
                      +[]() -> std::string { throw 1; }}) {
    CatalogSignIn other(reader, offlineRequest);
    require(other.update(Activity::catalogAction) && other.refreshing(), "missing restore status");
    login.request();
    settle(other);
    require(other.status.empty() && other.refreshToken.empty() && other.accessToken.empty() &&
                !other.update(Activity::catalogAction), "denied lookup left stale state or retried");
    require(login.take(other.refreshing(), false) && !login.take(false, false),
            "queued Login was lost or repeated");
  }
  require(!cancelled.update(Activity::catalogAction) && !cancelled.refreshing() &&
              cancelled.accessToken.empty() && cancelled.refreshToken.empty() && requests == 1 &&
              reads == 3, "cancelled lookup revived an old session");
  int redirects = 0;
  const auto redirected = t3k::downloadCatalogAsset(
      "https://models.example.test/first.nam", {},
      [&redirects](const std::string& endpoint, std::string_view) {
        ++redirects;
        if (redirects == 1) {
          return pulp::runtime::HttpResponse{
              .status_code = 302,
              .headers = {{"LoCaTiOn", "https://models.example.test/final.nam"}}};
        }
        require(endpoint == "https://models.example.test/final.nam", "redirect target was not normalized");
        return pulp::runtime::HttpResponse{.status_code = 200, .body = "model"};
      },
      [] { return false; });
  require(redirected.error.empty() && redirected.bytes.size() == 5 && redirects == 2,
          "mixed-case redirect header was not followed");
  int failedRedirectCalls = 0;
  const auto failedRedirect = t3k::downloadCatalogAsset(
      "https://models.example.test/fail.nam", {},
      [&failedRedirectCalls](const std::string&, std::string_view) {
        ++failedRedirectCalls;
        return pulp::runtime::HttpResponse{.status_code = 302,
            .headers = {{"Location", "https://models.example.test/should-not-follow.nam"}},
            .error = "transport failed"};
      },
      [] { return false; });
  require(!failedRedirect.error.empty(), "transport error incorrectly followed redirect");
  require(failedRedirectCalls == 1, "transport-error redirect issued a second transfer");

  CatalogSignIn deviceFlow([]() -> std::string { return {}; }, deviceFlowTransport);
  deviceFlow.start();
  const auto deviceDeadline = std::chrono::steady_clock::now() + 10s;
  while (deviceFlow.code.empty() && std::chrono::steady_clock::now() < deviceDeadline) {
    deviceFlow.update(Activity::idle);
    std::this_thread::sleep_for(1ms);
  }
  require(deviceFlow.code == "ABCD-1234" && deviceRequests == 1,
          "device authorization did not expose its active code");
  std::this_thread::sleep_for(1100ms);
  const auto pollDeadline = std::chrono::steady_clock::now() + 10s;
  while (deviceRequests < 2 && std::chrono::steady_clock::now() < pollDeadline) {
    deviceFlow.update(Activity::idle);
    std::this_thread::sleep_for(1ms);
  }
  require(deviceRequests == 2, "device poll was not submitted");
  for (int frame = 0; frame < 100; ++frame) {
    require(!deviceFlow.update(Activity::idle) && deviceFlow.code == "ABCD-1234" &&
                deviceRequests == 2,
            "transport-error device poll was retried without backoff or lost its code");
    std::this_thread::sleep_for(1ms);
  }
  deviceFlow.cancel();
  for (auto submit : {
           +[](pulp::runtime::BackgroundJobFunction) -> pulp::runtime::BackgroundJobHandle { throw 1; },
           +[](pulp::runtime::BackgroundJobFunction) { return pulp::runtime::BackgroundJobHandle{}; }}) {
    CatalogSignIn unavailable(delayedRead, offlineRequest, submit);
    login.request();
    require(unavailable.update(Activity::catalogAction) && !unavailable.refreshing() &&
                unavailable.status.empty() && login.take(unavailable.refreshing(), false) &&
                !unavailable.update(Activity::catalogAction) && reads == 3 && requests == 1,
            "failed worker submission blocked manual Login or retried");
  }
  // A queue can retain the work and then fail before returning a handle.
  // Start that work only after the submitting editor is gone.
  static pulp::runtime::BackgroundJobFunction retained;
  {
    CatalogSignIn failed([]() -> std::string {
      require(false, "a retained job opened a prompt after failed submission");
      return {};
    }, offlineRequest, [](pulp::runtime::BackgroundJobFunction job) -> pulp::runtime::BackgroundJobHandle {
      retained = std::move(job);
      throw 1;
    });
    require(failed.update(Activity::catalogAction) && !failed.refreshing() && retained,
            "enqueue-then-throw did not leave a usable editor");
  }
  auto orphan = t3k::catalogJobs().submit({}, std::move(retained));
  orphan.wait();
  std::puts("PASS: delayed restore, editor progress, independent catalog, Login, Back, cancellation, "
            "overlapping editors, teardown, missing or invalid sign-in, worker failure");
}
