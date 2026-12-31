#pragma once

#include "Catalog.hpp"
#include "CatalogRefreshPolicy.hpp"
#include "CatalogSession.hpp"

#include <pulp/runtime/url.hpp>

#include <algorithm>
#include <chrono>
#include <memory>
#include <string>

namespace t3k {

// One editor's view of the shared session, and its own device sign-in.
class CatalogSignIn {
public:
  static constexpr std::string_view clientId = T3K_CATALOG_CLIENT_ID;

  static constexpr std::string_view signOutStatus(bool erased) noexcept {
    return CatalogRefreshPolicy::signOutStatus(erased);
  }

  explicit CatalogSignIn(std::shared_ptr<CatalogSession> session = catalogSession(),
                         decltype(&catalogRequest) request = catalogRequest,
                         CatalogJobSubmit submitRequest = nullptr)
      : session_(std::move(session)), request_(request), submitRequest_(std::move(submitRequest)) {}
  CatalogSignIn(const CatalogSignIn&) = delete;
  CatalogSignIn& operator=(const CatalogSignIn&) = delete;
  ~CatalogSignIn() { cancel(); }

  // Signs out every editor of this module.
  [[nodiscard]] bool signOut() {
    cancel();
    const bool erased = session_->signOut();
    showSession();
    return erased;
  }

  void start() {
    checkHint_ = false;
    refreshPolicy_.discardRestore();
    cancel();
    status = "Requesting a sign-in code…";
    if (!submit("/api/v1/oauth/device_authorization", "client_id=" + std::string(clientId)))
      status = "Could not start TONE3000 sign-in. Try again.";
  }

  void cancel() {
    job_.cancel();
    response_.reset();
    deviceCode_.clear();
    code.clear();
    verificationUrl.clear();
    verificationCompleteUrl.clear();
  }

  // Runs on the editor thread. True if the editor has something new to show.
  bool update(CatalogRefreshPolicy::Activity activity) {
    // Without a system dialog in the way, opening the editor is enough.
    if (session_->restoresSilently()) activity = CatalogRefreshPolicy::Activity::catalogAction;
    if (std::exchange(checkHint_, false) && activity == CatalogRefreshPolicy::Activity::idle &&
        !clientId.empty()) session_->checkSavedSignIn();
    if (refreshPolicy_.beginRestore(activity, !clientId.empty())) session_->restore();
    session_->renewWhenDue();
    const bool deviceChanged = updateDevice();
    if (session_->revision() == shown_) return deviceChanged;
    showSession();
    return true;
  }

  bool requesting() const { return response_ && deviceCode_.empty(); }
  bool refreshing() const { return refreshing_; }
  bool signedIn() const { return signedIn_; }
  std::string_view accountLabel() const {
    // The account control has only two steady-state actions. A saved refresh
    // grant is an account, even while its access token is being restored or a
    // network outage leaves it temporarily unusable. Sign Out always clears
    // that grant and cancels the pending restore. A metadata hint is enough to
    // avoid a Sign In/Sign Out flicker before the explicit catalog restore.
    return (signedIn_ || refreshing_ || hint_ == CatalogStore::Read::found ||
            session_->view().hint == CatalogStore::Read::found) ? "Sign Out" : "Sign In";
  }
  const std::shared_ptr<CatalogSession>& session() const { return session_; }

  std::string status;
  std::string code;
  std::string verificationUrl;
  std::string verificationCompleteUrl;

private:
  friend struct LevelControlsTestAccess;
  using Clock = std::chrono::steady_clock;

  void showSession() {
    auto view = session_->view();
    shown_ = view.revision;
    refreshing_ = view.refreshing;
    signedIn_ = view.signedIn;
    hint_ = view.hint;
    // Another editor signed in. This one's code has nothing left to do.
    if (signedIn_) cancel();
    if (deviceCode_.empty() && !response_) status = std::move(view.status);
  }

  bool updateDevice() {
    const auto now = Clock::now();
    if (!deviceCode_.empty() && now >= codeExpires_) {
      cancel();
      status = "Sign-in code expired";
      return true;
    }
    if (!response_) {
      if (!deviceCode_.empty() && now >= nextPoll_) {
        if (!submit("/api/v1/oauth/token",
                    "grant_type=urn%3Aietf%3Aparams%3Aoauth%3Agrant-type%3Adevice_code&device_code=" +
                    pulp::runtime::form_encode(deviceCode_) + "&client_id=" + std::string(clientId))) {
          pollInterval_ += std::chrono::seconds(5);
          nextPoll_ = now + pollInterval_;
        }
      }
      return false;
    }
    if (!job_.is_finished()) return false;
    const auto response = std::exchange(response_, {});
    // Transport failures are intentionally non-JSON, even when the HTTP
    // layer supplied a partial body before reporting the error. Parse an empty
    // document so stale or partial error payloads cannot erase a saved grant.
    const auto reply = response->error.empty()
        ? nlohmann::json::parse(response->body, nullptr, false)
        : nlohmann::json{};
    const auto text = [&reply](const char* key) -> std::string {
      if (!reply.is_object() || !reply.contains(key) || !reply[key].is_string()) return {};
      return reply[key].get<std::string>();
    };
    const auto seconds = [&reply](const char* key, int fallback) {
      if (!reply.is_object() || !reply.contains(key) || !reply[key].is_number_integer())
        return std::chrono::seconds(fallback);
      return std::chrono::seconds(std::clamp(reply[key].get<std::int64_t>(), std::int64_t{1},
                                             std::int64_t{86400}));
    };

    if (deviceCode_.empty()) {
      auto deviceCode = text("device_code");
      auto userCode = text("user_code");
      auto url = text("verification_uri");
      if (!response->ok() || deviceCode.empty() || deviceCode.size() > 4096 ||
          userCode.empty() || userCode.size() > 40 ||
          userCode.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-") !=
              std::string::npos || !isVerificationUrl(url)) {
        status = CatalogLoginIntent::startFailure(response->status_code, !response->error.empty(),
                                                  text("error"));
        return true;
      }
      deviceCode_ = std::move(deviceCode);
      code = std::move(userCode);
      verificationUrl = std::move(url);
      auto complete = text("verification_uri_complete");
      verificationCompleteUrl = isVerificationUrl(complete) ? std::move(complete) : verificationUrl;
      pollInterval_ = seconds("interval", 5);
      nextPoll_ = now + pollInterval_;
      codeExpires_ = now + seconds("expires_in", 600);
      status = "Enter this code on TONE3000";
      return true;
    }

    if (CatalogTokenReply token(*response); token.granted()) {
      cancel();
      session_->accept(std::move(token.grant));  // update() shows the outcome
      return true;
    }
    const auto error = text("error");
    if (error == "slow_down" || !response->error.empty()) pollInterval_ += std::chrono::seconds(5);
    if (error == "authorization_pending" || error == "slow_down" || !response->error.empty()) {
      nextPoll_ = now + pollInterval_;
      return false;
    }
    cancel();
    status = error == "access_denied" ? "Sign-in declined" : "Could not sign in to TONE3000";
    return true;
  }

  static bool isVerificationUrl(std::string_view url) {
    if (url.empty() || url.size() > 512) return false;
    const auto parsed = pulp::runtime::Url::parse(url);
    return parsed && parsed->scheme == "https" &&
           (parsed->host == "www.tone3000.com" || parsed->host == "tone3000.com") &&
           parsed->user.empty() && parsed->password.empty() && parsed->effective_port() == 443;
  }

  [[nodiscard]] bool submit(std::string_view route, std::string form) noexcept {
    try {
      auto reply = std::make_shared<pulp::runtime::HttpResponse>();
      job_ = submitCatalogJob("TONE3000 sign-in",
          [reply, request = request_, route, form = std::move(form)](auto& job) {
            try {
              *reply = request(job, route, std::move(form), {});
            } catch (...) {
              reply->error = "Request failed";
            }
          }, submitRequest_);
      if (!job_.valid()) return false;
      response_ = std::move(reply);
      return true;
    } catch (...) {
      return false;
    }
  }

  const std::shared_ptr<CatalogSession> session_;
  decltype(&catalogRequest) request_;
  CatalogJobSubmit submitRequest_;
  std::uint64_t shown_ = 0;
  bool refreshing_ = false;
  bool signedIn_ = false;
  bool checkHint_ = true;
  CatalogStore::Read hint_ = CatalogStore::Read::unavailable;
  std::shared_ptr<pulp::runtime::HttpResponse> response_;
  pulp::runtime::BackgroundJobHandle job_;
  std::string deviceCode_;
  std::chrono::seconds pollInterval_{5};
  CatalogRefreshPolicy refreshPolicy_;
  Clock::time_point nextPoll_;
  Clock::time_point codeExpires_;
};

}  // namespace t3k
