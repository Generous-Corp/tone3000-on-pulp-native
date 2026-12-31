#include "CatalogSignIn.hpp"

#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <netinet/in.h>
#include <semaphore>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

void checkCatalogSession();

namespace {
using namespace std::chrono_literals;
using t3k::CatalogSession;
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

// A store whose read waits like an open system dialog.
struct PromptStore final : t3k::CatalogStore {
  explicit PromptStore(std::string (*reader)()) : reader(reader) {}
  bool readsSilently() const override { return false; }
  Read read(t3k::CatalogGrant& grant) override {
    grant.refresh = reader();
    return grant.refresh.empty() ? Read::empty : Read::found;
  }
  bool write(const t3k::CatalogGrant&) override { return true; }
  bool erase() override { return true; }
  Write replace(std::string_view, const t3k::CatalogGrant*) override { return Write::failed; }
  std::string (*reader)();
};

void holdRead() {
  require(std::this_thread::get_id() != editorThread, "saved sign-in read blocked the editor");
  ++reads;
  entered.release();
  require(releaseRead.try_acquire_for(10s), "saved sign-in read was never released");
}

std::string delayedRead() {
  holdRead();
  return "sample-saved";
}

pulp::runtime::HttpResponse offlineRequest(std::string_view route, std::string form) {
  require(route == "/api/v1/oauth/token" &&
              form == "grant_type=refresh_token&refresh_token=sample-saved&client_id=offline-test",
          "unexpected request or duplicate Login");
  ++requests;
  // A refresh with no replacement keeps the saved value without touching storage.
  return {.status_code = 200, .body = R"({"access_token":"sample-session"})"};
}

std::shared_ptr<CatalogSession> openSession(std::string (*reader)()) {
  return std::make_shared<CatalogSession>(std::make_shared<PromptStore>(reader), offlineRequest, "offline-test");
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

// A server that resets the connection must not end the host with SIGPIPE.
// The first request is reset before its first write, the second one in the
// middle of an upload.
void checkResetConnections() {
  std::signal(SIGPIPE, SIG_DFL);
  const int server = socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in address{.sin_family = AF_INET, .sin_addr = {.s_addr = htonl(INADDR_LOOPBACK)}};
  socklen_t length = sizeof(address);
  require(server >= 0 && bind(server, reinterpret_cast<sockaddr*>(&address), length) == 0 &&
              listen(server, 1) == 0 && getsockname(server, reinterpret_cast<sockaddr*>(&address), &length) == 0,
          "could not start the resetting server");
  const auto origin = "://127.0.0.1:" + std::to_string(ntohs(address.sin_port)) + "/";
  for (const bool upload : {false, true}) {
    std::thread reset([&] {
      const int client = accept(server, nullptr, nullptr);
      char bytes[4096];
      if (upload) recv(client, bytes, sizeof(bytes), 0);
      const linger now{.l_onoff = 1, .l_linger = 0};
      setsockopt(client, SOL_SOCKET, SO_LINGER, &now, sizeof(now));
      close(client);
    });
    pulp::runtime::HttpResponse response;
    t3k::catalogJobs().submit({}, [&](auto& job) {
      response = t3k::catalogTransfer(job, (upload ? "http" : "https") + origin,
                                      std::string(upload ? 8 * 1024 * 1024 : 0, 'a'), {}, 1024, 5);
    }).wait();
    reset.join();
    require(!response.error.empty() && response.body.empty(), "a reset connection did not report an error");
  }
  close(server);
}

void checkRequestSubmission() {
  using pulp::runtime::BackgroundJobFunction;
  using pulp::runtime::BackgroundJobHandle;
  const auto nothing = +[] { return std::string{}; };
  const auto enqueue = +[](BackgroundJobFunction job) {
    return t3k::catalogJobs().submit({}, std::move(job));
  };
  // A worker may be queued even when submission never returns a handle.
  static BackgroundJobFunction retained;
  static int attempts = 0;
  const auto reject = +[](BackgroundJobFunction job) -> BackgroundJobHandle {
    ++attempts;
    retained = std::move(job);
    throw 1;
  };
  {
    CatalogSignIn login(openSession(nothing), deviceFlowTransport, reject);
    login.start();
    require(attempts == 1 && !login.requesting() && t3k::CatalogLoginIntent::canRetry(login, true) &&
                !login.status.empty(), "failed device submission blocked retry");
  }
  auto orphan = enqueue(std::move(retained));
  orphan.wait();
  require(deviceRequests == 0, "failed submission still issued a device request");

  static int deviceAttempts = 0;
  const auto sometimesUnavailable = +[](BackgroundJobFunction job) {
    if (++deviceAttempts == 2) return t3k::catalogJobs().submit({}, std::move(job));
    return BackgroundJobHandle{};
  };
  CatalogSignIn device(openSession(nothing), deviceFlowTransport, sometimesUnavailable);
  device.start();
  require(t3k::CatalogLoginIntent::retry(device, true), "empty handle blocked manual retry");
  const auto deadline = std::chrono::steady_clock::now() + 10s;
  while (deviceAttempts < 3 && std::chrono::steady_clock::now() < deadline) {
    device.update(Activity::idle);
    std::this_thread::sleep_for(1ms);
  }
  for (int frame = 0; frame < 100; ++frame)
    require(!device.update(Activity::idle) && deviceAttempts == 3 && device.code == "ABCD-1234" &&
                deviceRequests == 1, "failed poll submission lost the code or retried without delay");
  device.cancel();
  deviceRequests = 0;

  static std::atomic<int> workerCalls{0};
  CatalogSignIn failed(openSession(nothing),
      [](pulp::runtime::BackgroundJobContext&, std::string_view, std::string,
         std::string_view) -> pulp::runtime::HttpResponse {
        ++workerCalls;
        throw 1;
      });
  failed.start();
  require(failed.requesting(), "throwing request never reached the queue");
  const auto finishBy = std::chrono::steady_clock::now() + 10s;
  while (failed.requesting() && std::chrono::steady_clock::now() < finishBy) {
    failed.update(Activity::idle);
    std::this_thread::sleep_for(1ms);
  }
  require(workerCalls == 1 && t3k::CatalogLoginIntent::canRetry(failed, true) &&
              failed.status == "Could not reach TONE3000. Check your connection.",
          "throwing request did not allow a fresh sign-in");
  for (int frame = 0; frame < 100; ++frame)
    require(!failed.update(Activity::idle) && !failed.requesting() && workerCalls == 1,
            "throwing worker caused a request loop");
}
} // namespace

int main() {
  checkResetConnections();
  checkCatalogSession();
  const auto session = openSession(delayedRead);
  CatalogSignIn auth(session);
  t3k::CatalogLoginIntent login;
  auth.update(Activity::idle);
  require(!auth.refreshing() && reads == 0, "idle triggered a read");
  require(auth.update(Activity::catalogAction) && auth.refreshing(), "catalog did not start restore");
  require(entered.try_acquire_for(10s), "reader was not started");
  login.request();
  login.request();
  require(!login.take(auth.refreshing(), false) && !login.canRetry(auth, true),
          "Login overtook the saved sign-in lookup");
  for (int frame = 0; frame < 100; ++frame)
    require(!auth.update(Activity::catalogAction) && auth.refreshing(), "duplicate read");
  {
    CatalogSignIn other(session);
    require(other.update(Activity::catalogAction) && other.refreshing(),
            "second editor did not show the restore in progress");
    require(!other.update(Activity::idle) && reads == 1, "unexpected overlapping OS prompts");
  } // Closing it must neither cancel the shared lookup nor start another one.
  login.dismiss(auth);
  require(auth.refreshing(), "Back cancelled the saved sign-in lookup");
  std::binary_semaphore networkRan{0};
  auto network = t3k::catalogJobs().submit({}, [&](auto&) { networkRan.release(); });
  require(networkRan.try_acquire_for(10s), "system prompt starved catalog traffic");
  network.wait();
  login.request();
  releaseRead.release();
  settle(auth);
  require(!login.take(auth.refreshing(), auth.signedIn()) &&
              session->view().access == "sample-session" && reads == 1 && requests == 1,
          "saved sign-in did not win over Login");

  const auto signedOut = openSession(delayedRead);
  {
    CatalogSignIn closing(signedOut);
    closing.update(Activity::catalogAction);
    require(entered.try_acquire_for(10s), "a second session shared the previous lookup");
    require(closing.signOut(), "logout failed during a lookup");
    // The read stays active. The release below proves that neither logout nor
    // closing the editor waits for a dialog.
  }
  releaseRead.release();
  while (signedOut->view().refreshing) std::this_thread::sleep_for(1ms);
  require(signedOut->view().access.empty() && requests == 1 && reads == 2, "a lookup revived an old session");
  // A fast denial can finish before the first editor update sees the lookup.
  // Hold each read until Login is queued so this tests that exact ordering.
  for (auto reader : {+[] { holdRead(); return std::string{}; },
                      +[] { holdRead(); return std::string{"bad value"}; },
                      +[]() -> std::string { holdRead(); throw 1; }}) {
    CatalogSignIn other(openSession(reader));
    require(other.update(Activity::catalogAction) && other.refreshing(), "missing restore status");
    require(entered.try_acquire_for(10s), "denied lookup never started");
    login.request();
    require(!login.take(other.refreshing(), false), "Login overtook a pending lookup");
    releaseRead.release();
    settle(other);
    require(other.status.empty() && !other.signedIn() &&
                !other.update(Activity::catalogAction), "denied lookup left stale state or retried");
    require(login.take(other.refreshing(), false) && !login.take(false, false),
            "queued Login was lost or repeated");
  }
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

  checkRequestSubmission();
  CatalogSignIn deviceFlow(openSession([] { return std::string{}; }), deviceFlowTransport);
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
  std::puts("PASS: reset connections, delayed restore, editor progress, independent catalog, Login, Back, cancellation, "
            "overlapping editors, teardown, missing or invalid sign-in, worker failure");
}
