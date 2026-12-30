#pragma once

#include "Catalog.hpp"
#include "CatalogRefreshPolicy.hpp"

#include <pulp/runtime/url.hpp>

#include <algorithm>
#include <chrono>
#include <memory>
#include <string>
#if defined(__APPLE__)
#include <Security/Security.h>
#endif

namespace t3k {

class CatalogSignIn {
public:
  static constexpr std::string_view clientId = T3K_CATALOG_CLIENT_ID;

  static constexpr std::string_view signOutStatus(bool erased) noexcept {
    return CatalogRefreshPolicy::signOutStatus(erased);
  }

  CatalogSignIn() = default;
  CatalogSignIn(std::string (*readSaved)(), decltype(&catalogRequest) request,
                CatalogJobSubmit submitLookup = scheduleLookup, CatalogJobSubmit submitRequest = nullptr)
      : readSaved_(readSaved), request_(request), submitLookup_(submitLookup),
        submitRequest_(submitRequest) {}
  CatalogSignIn(const CatalogSignIn&) = delete;
  CatalogSignIn& operator=(const CatalogSignIn&) = delete;
  ~CatalogSignIn() { cancel(); }

private:
  static std::string readSavedRefreshToken() {
#if defined(__APPLE__)
    UInt32 length = 0;
    void* data = nullptr;
    if (SecKeychainFindGenericPassword(nullptr, sizeof(service_) - 1, service_,
                                       sizeof(account_) - 1, account_, &length, &data, nullptr) == errSecSuccess) {
      const auto freeData = [](void* p) { SecKeychainItemFreeContent(nullptr, p); };
      std::unique_ptr<void, decltype(freeData)> stored(data, freeData);
      if (data && length <= 8192) return std::string(static_cast<const char*>(data), length);
    }
#endif
    return {};
  }

  // An OS approval dialog can outlive this editor. Keep it off the editor
  // thread and leave the catalog worker available to other instances.
  static pulp::runtime::BackgroundJobHandle scheduleLookup(pulp::runtime::BackgroundJobFunction read) {
    static pulp::runtime::BackgroundJobService lookups;
    return lookups.submit({.name = "TONE3000 saved sign-in"}, std::move(read));
  }

  void beginLookup() noexcept {
    try {
      auto saved = std::make_shared<std::string>();
      status = "Restoring TONE3000 sign-in…";
      job_ = submitCatalogJob("TONE3000 saved sign-in", [saved, read = readSaved_](auto& job) {
        try {
          auto token = read();
          if (!job.is_cancelled() && CatalogRefreshPolicy::validToken(token))
            *saved = std::move(token);
        } catch (...) {
          // An unavailable store should still allow a manual sign-in.
        }
      }, submitLookup_);
      if (job_.valid()) {
        lookup_ = std::move(saved);
        return;
      }
    } catch (...) {
      // Worker creation or submission can fail before a handle is returned.
    }
    status.clear();
  }

  std::shared_ptr<std::string> lookup_;
  std::string (*readSaved_)() = readSavedRefreshToken;
  decltype(&catalogRequest) request_ = catalogRequest;
  CatalogJobSubmit submitLookup_ = scheduleLookup;
  CatalogJobSubmit submitRequest_ = nullptr;

public:
  [[nodiscard]] bool signOut() {
    refreshPolicy_.discardRestore();
    cancel();
    accessToken.clear();
    refreshToken.clear();
    const bool erased = eraseSavedRefreshToken();
    status = signOutStatus(erased);
    return erased;
  }

  void start() {
    refreshPolicy_.discardRestore();
    cancel();
    status = "Requesting a sign-in code…";
    if (!submit("/api/v1/oauth/device_authorization", "client_id=" + std::string(clientId)))
      status = "Could not start TONE3000 sign-in. Try again.";
  }

  void cancel() {
    refreshing_ = false;
    job_.cancel();
    if (lookup_) status.clear();
    lookup_.reset();
    response_.reset();
    deviceCode_.clear();
    code.clear();
    verificationUrl.clear();
    verificationCompleteUrl.clear();
  }

  bool update(CatalogRefreshPolicy::Activity activity) {
    if (refreshPolicy_.beginRestore(activity, !clientId.empty())) {
      beginLookup();
      return true;
    }
    if (lookup_) {
      if (!job_.is_finished()) return false;
      refreshToken = std::move(*lookup_);
      lookup_.reset();
      if (refreshToken.empty()) {
        status.clear();
        return true;
      }
    }
    const auto now = Clock::now();
    if (!accessToken.empty() && now >= tokenExpires_) {
      accessToken.clear();
      status = "Sign-in expired";
      return true;
    }
    if (!deviceCode_.empty() && now >= codeExpires_) {
      cancel();
      status = "Sign-in code expired";
      return true;
    }
    if (!response_) {
      if (refreshPolicy_.canRefresh(now, accessToken.empty(), !refreshToken.empty(),
                                    deviceCode_.empty(), !refreshing_)) {
        refreshing_ = true;
        status = "Restoring TONE3000 sign-in…";
        if (!submit("/api/v1/oauth/token", "grant_type=refresh_token&refresh_token=" +
                    pulp::runtime::form_encode(refreshToken) + "&client_id=" + std::string(clientId))) {
          refreshing_ = false;
          refreshPolicy_.defer(now);
          status = "Could not restore TONE3000 sign-in";
        }
        return true;
      }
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

    if (deviceCode_.empty() && !refreshing_) {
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

    if (auto token = text("access_token"); response->ok() && CatalogRefreshPolicy::validToken(token)) {
      accessToken = std::move(token);
      tokenExpires_ = now + seconds("expires_in", 3600);
      const auto storage = CatalogRefreshPolicy::acceptGrant(refreshing_, text("refresh_token"), refreshToken);
      const auto persistence = storage == CatalogRefreshPolicy::Storage::erase
          ? eraseSavedRefreshToken()
          : storage == CatalogRefreshPolicy::Storage::write
              ? writeSavedRefreshToken(refreshToken)
              : true;
      switch (CatalogRefreshPolicy::grantPersistenceOutcome(refreshing_, storage, persistence)) {
      case CatalogRefreshPolicy::GrantPersistenceOutcome::reject:
        accessToken.clear();
        refreshToken.clear();
        cancel();
        status = "Could not finish TONE3000 sign-in";
        return true;
      case CatalogRefreshPolicy::GrantPersistenceOutcome::retainSession:
        cancel();
        refreshPolicy_.defer(now);
        status = "Signed in, but could not save TONE3000 sign-in";
        return true;
      case CatalogRefreshPolicy::GrantPersistenceOutcome::complete:
        break;
      }
      cancel();
      status = "Signed in to TONE3000";
      return true;
    }
    const auto error = text("error");
    if (refreshing_) {
      if (error == "invalid_grant") {
        const bool erased = signOut();
        if (!erased) {
          status = signOutStatus(false);
          return true;
        }
      }
      else {
        cancel();
        refreshPolicy_.defer(now);
      }
      status = "Could not restore TONE3000 sign-in";
      return true;
    }
    if (error == "slow_down" || !response->error.empty()) pollInterval_ += std::chrono::seconds(5);
    if (error == "authorization_pending" || error == "slow_down" || !response->error.empty()) {
      nextPoll_ = now + pollInterval_;
      return false;
    }
    refreshing_ = false;
    cancel();
    status = error == "access_denied" ? "Sign-in declined" : "Could not sign in to TONE3000";
    return true;
  }

  bool requesting() const { return response_ && deviceCode_.empty(); }
  bool refreshing() const { return lookup_ || refreshing_; }

  std::string status;
  std::string code;
  std::string verificationUrl;
  std::string verificationCompleteUrl;
  std::string accessToken;
  std::string refreshToken;

private:
  bool refreshing_ = false;
  static constexpr char service_[] = "com.generouscorp.tone3000.oauth";
  static constexpr char account_[] = "catalog";
  static bool eraseSavedRefreshToken() {
#if defined(__APPLE__)
    SecKeychainItemRef item = nullptr;
    const auto lookup = SecKeychainFindGenericPassword(nullptr, sizeof(service_) - 1, service_,
        sizeof(account_) - 1, account_, nullptr, nullptr, &item);
    if (lookup == errSecItemNotFound) return true;
    if (lookup != errSecSuccess) return false;
    const auto deletion = SecKeychainItemDelete(item);
    CFRelease(item);
    return CatalogRefreshPolicy::persistentEraseSucceeded(
        true, deletion == errSecSuccess || deletion == errSecItemNotFound);
#else
    return true;
#endif
  }

  static bool writeSavedRefreshToken(std::string_view token) {
#if defined(__APPLE__)
    SecKeychainItemRef item = nullptr;
    const auto lookup = SecKeychainFindGenericPassword(nullptr, sizeof(service_) - 1, service_,
        sizeof(account_) - 1, account_, nullptr, nullptr, &item);
    if (lookup == errSecSuccess) {
      const auto result = SecKeychainItemModifyAttributesAndData(
          item, nullptr, static_cast<UInt32>(token.size()), token.data());
      CFRelease(item);
      return result == errSecSuccess;
    }
    if (lookup != errSecItemNotFound) return false;
    return SecKeychainAddGenericPassword(nullptr, sizeof(service_) - 1, service_,
        sizeof(account_) - 1, account_, static_cast<UInt32>(token.size()), token.data(), nullptr) ==
        errSecSuccess;
#else
    (void)token;
    return true;
#endif
  }

  using Clock = std::chrono::steady_clock;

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

  std::shared_ptr<pulp::runtime::HttpResponse> response_;
  pulp::runtime::BackgroundJobHandle job_;
  std::string deviceCode_;
  std::chrono::seconds pollInterval_{5};
  CatalogRefreshPolicy refreshPolicy_;
  Clock::time_point nextPoll_;
  Clock::time_point codeExpires_;
  Clock::time_point tokenExpires_;
};

}  // namespace t3k
