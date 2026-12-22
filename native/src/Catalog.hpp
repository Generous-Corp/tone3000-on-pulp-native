#pragma once

#include "ArtworkUrl.hpp"

#include <json.hpp>
#include <pulp/runtime/background_job.hpp>
#include <pulp/runtime/http.hpp>
#include <pulp/runtime/log.hpp>
#include <pulp/runtime/url.hpp>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#if TARGET_OS_OSX
#include <curl/curl.h>
#endif
#endif

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace t3k {

struct CatalogGear {
  std::string_view id;
  const char* label;
  int chipWidth;
};

inline constexpr CatalogGear catalogGears[] = {
    {"amp-cab", "Amp + Cab", 130},
    {"amp", "Amp Head", 126},
    {"cab", "Cabinet", 112},
    {"pedal", "Pedal", 92},
    {"outboard", "Outboard", 124},
    {"space", "Spaces", 106},
    {"experimental", "Experimental", 144},
};

struct CatalogTone {
  std::string title;
  std::string url;
  int id = 0;
  std::string format;
  std::string gear;
  std::string creator;
  std::string artwork;
  int downloads = 0;
  int modelCount = 0;
  int modelPosition = 0;
  bool hasA2Models = false;
};

struct CatalogResult {
  std::vector<CatalogTone> tones;
  std::string error;
  int totalPages = 1;
  bool needsSignIn = false;
};

inline constexpr std::string_view catalogOrigin = "https://www.tone3000.com";

inline pulp::runtime::HttpResponse catalogTransfer(pulp::runtime::BackgroundJobContext& job,
                                                   const std::string& endpoint, const std::string& form,
                                                    std::string_view accessToken,
                                                    std::size_t maxResponseBytes, int timeout) {
  std::string body;
#if defined(__APPLE__) && TARGET_OS_OSX
  // Use the system TLS trust store for the catalog on macOS.
  const std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> request(curl_easy_init(), curl_easy_cleanup);
  if (!request) return {.error = "Could not initialize HTTPS"};
  struct Transfer {
    std::string& body;
    pulp::runtime::BackgroundJobContext& job;
    std::size_t limit;
  } transfer{body, job, maxResponseBytes};
  curl_easy_setopt(request.get(), CURLOPT_URL, endpoint.c_str());
  if (!form.empty())
    curl_easy_setopt(request.get(), CURLOPT_POSTFIELDS, form.c_str());
  const std::string authorization = "Authorization: Bearer " + std::string(accessToken);
  const std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> headers(
      accessToken.empty() ? nullptr : curl_slist_append(nullptr, authorization.c_str()), curl_slist_free_all);
  if (!accessToken.empty() && !headers) return {.error = "Could not initialize HTTPS headers"};
  curl_easy_setopt(request.get(), CURLOPT_HTTPHEADER, headers.get());
  curl_easy_setopt(request.get(), CURLOPT_TIMEOUT, static_cast<long>(timeout));
  curl_easy_setopt(request.get(), CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(request.get(), CURLOPT_NOPROGRESS, 0L);
  curl_easy_setopt(request.get(), CURLOPT_XFERINFODATA, &job);
  curl_easy_setopt(request.get(), CURLOPT_XFERINFOFUNCTION,
      +[](void* context, curl_off_t, curl_off_t, curl_off_t, curl_off_t) -> int {
        return static_cast<pulp::runtime::BackgroundJobContext*>(context)->is_cancelled() ? 1 : 0;
      });
  curl_easy_setopt(request.get(), CURLOPT_WRITEDATA, &transfer);
  curl_easy_setopt(request.get(), CURLOPT_WRITEFUNCTION,
      +[](char* bytes, std::size_t size, std::size_t count, void* context) -> std::size_t {
        auto& state = *static_cast<Transfer*>(context);
        const auto length = size * count;
        if (state.job.is_cancelled() || length > state.limit - state.body.size()) return 0;
        try {
          state.body.append(bytes, length);
          return length;
        } catch (...) {
          return 0;
        }
      });
  const auto status = curl_easy_perform(request.get());
  long httpStatus = 0;
  curl_easy_getinfo(request.get(), CURLINFO_RESPONSE_CODE, &httpStatus);
  pulp::runtime::HttpResponse response{.status_code = static_cast<int>(httpStatus), .body = std::move(body),
                                       .error = status == CURLE_OK ? "" : curl_easy_strerror(status)};
  char* redirect = nullptr;
  if (curl_easy_getinfo(request.get(), CURLINFO_REDIRECT_URL, &redirect) == CURLE_OK && redirect)
    response.headers.emplace("location", redirect);
  return response;
#else
  pulp::runtime::HttpHeaders headers;
  if (!accessToken.empty()) headers.emplace("Authorization", "Bearer " + std::string(accessToken));
  auto response = pulp::runtime::http_request({
      .url = endpoint,
      .method = form.empty() ? "GET" : "POST",
      .body = form,
      .content_type = "application/x-www-form-urlencoded",
      .headers = std::move(headers),
      .timeout_seconds = timeout,
      .on_chunk = [&](std::string_view chunk) {
        if (job.is_cancelled() || chunk.size() > maxResponseBytes - body.size()) return false;
        body.append(chunk);
        return true;
      },
  });
  response.body = std::move(body);
  return response;
#endif
}

inline pulp::runtime::HttpResponse catalogRequest(pulp::runtime::BackgroundJobContext& job,
                                                  std::string_view route, std::string form = {},
                                                  std::string_view accessToken = {}) {
  return catalogTransfer(job, std::string(catalogOrigin) + std::string(route), form, accessToken,
                         512 * 1024, 5);
}

struct CatalogAsset {
  std::vector<uint8_t> bytes;
  std::string error;
  bool needsSignIn = false;
};

inline bool isCatalogDownloadUrl(std::string_view url) {
  if (!url.starts_with("https://") || url.find_first_of("\\\t\r\n ") != url.npos) return false;
  url.remove_prefix(8);
  const auto slash = url.find('/');
  return slash != url.npos && slash > 0 &&
         url.substr(0, slash).find_first_not_of(
             "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") == url.npos;
}

inline bool isCatalogAuthenticatedDownloadUrl(std::string_view url) {
  return url.starts_with("https://www.tone3000.com/") ||
         url.starts_with("https://tone3000.com/");
}

template <typename Transfer, typename Cancelled>
CatalogAsset downloadCatalogAsset(std::string url, std::string_view token,
                                  Transfer transfer, Cancelled cancelled) {
  for (int hop = 0; hop < 5 && !cancelled() && isCatalogDownloadUrl(url); ++hop) {
    const bool firstParty = isCatalogAuthenticatedDownloadUrl(url);
    auto response = transfer(url, firstParty ? token : std::string_view{});
    if (cancelled()) break;
    if (response.ok() && !response.body.empty())
      return {.bytes = {response.body.begin(), response.body.end()}};
    if (firstParty && response.status_code == 401)
      return {.error = "Sign in to download tones", .needsSignIn = true};
    if (response.status_code == 403)
      return {.error = "TONE3000 denied this file download (403)."};
    if (response.status_code == 429)
      return {.error = "TONE3000 is rate limiting downloads. Try again later."};
    if (response.status_code < 300 || response.status_code >= 400) break;
    auto location = response.headers.find("location");
    if (location == response.headers.end()) location = response.headers.find("Location");
    if (location == response.headers.end()) break;
    if (location->second.starts_with("/") && !location->second.starts_with("//"))
      url = url.substr(0, url.find('/', 8)) + location->second;
    else
      url = location->second;
  }
  return {.error = "Could not download the model"};
}

inline CatalogAsset downloadCatalogAsset(pulp::runtime::BackgroundJobContext& job,
                                         std::string url, std::string_view token) {
  return downloadCatalogAsset(std::move(url), token,
      [&job](const std::string& endpoint, std::string_view authorization) {
        return catalogTransfer(job, endpoint, {}, authorization, 64 * 1024 * 1024, 30);
      }, [&job] { return job.is_cancelled(); });
}

struct CatalogModelDownload {
  CatalogTone model;
  CatalogAsset asset;
  bool hasOtherModels = false;
};

template <typename Download>
CatalogModelDownload downloadFirstCatalogModel(CatalogResult models, Download download) {
  if (models.tones.empty() || !models.error.empty()) {
    auto error = models.error.empty() ? std::string("No compatible models") : std::move(models.error);
    return {.asset = {.error = std::move(error), .needsSignIn = models.needsSignIn}};
  }
  const bool hasOtherModels = models.totalPages > 1 || models.tones.size() > 1;
  auto model = std::move(models.tones.front());
  auto asset = download(model.url);
  return {std::move(model), std::move(asset), hasOtherModels};
}

inline std::string catalogRoute(bool authenticated, std::string_view query, int page,
                                std::string_view gear = {}) {
  if (!authenticated) {
    auto path = std::string("/api/v1/tones/trending");
    if (!gear.empty()) path += "?gear=" + pulp::runtime::percent_encode(gear);
    return path;
  }
  auto path = "/api/v1/tones/search?page_size=10&page=" + std::to_string(page);
  if (!query.empty()) path += "&query=" + pulp::runtime::percent_encode(query);
  if (!gear.empty()) path += "&gears=" + pulp::runtime::percent_encode(gear);
  return path;
}

inline bool isCatalogToneUrl(std::string_view url) {
  constexpr std::string_view tonePrefix = "https://www.tone3000.com/tones/";
  if (!url.starts_with(tonePrefix)) return false;
  const auto slug = url.substr(tonePrefix.size());
  return !slug.empty() && slug.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") == slug.npos;
}

inline CatalogResult parseCatalogTones(std::string_view body) {
  const auto document = nlohmann::json::parse(body, nullptr, false);
  if (!document.is_object() || !document.contains("data") || !document["data"].is_array())
    return {{}, "Could not read the catalog response"};

  CatalogResult result;
  if (document.contains("total_pages") && document["total_pages"].is_number_integer())
    result.totalPages = static_cast<int>(std::clamp(document["total_pages"].get<std::int64_t>(),
                                                   std::int64_t{1}, std::int64_t{100000}));
  for (const auto& item : document["data"]) {
    if (!item.is_object() || !item.contains("title") || !item["title"].is_string() ||
        !item.contains("url") || !item["url"].is_string())
      continue;
    auto title = item["title"].get<std::string>();
    auto url = item["url"].get<std::string>();
    if (title.empty() || !isCatalogToneUrl(url)) continue;
    const int id = item.contains("id") && item["id"].is_number_integer() ? item["id"].get<int>() : 0;
    auto format = item.contains("format") && item["format"].is_string()
        ? item["format"].get<std::string>() : std::string{};
    const auto text = [](const nlohmann::json& object, const char* key) {
      const auto it = object.find(key);
      return it != object.end() && it->is_string() ? it->get<std::string>() : std::string{};
    };
    const auto count = [&](const char* key) {
      const auto it = item.find(key);
      return it != item.end() && it->is_number_integer()
          ? static_cast<int>(std::clamp(it->get<std::int64_t>(), std::int64_t{0}, std::int64_t{1000000000}))
          : 0;
    };
    CatalogTone tone{std::move(title), std::move(url), id, std::move(format)};
    tone.gear = text(item, "gear");
    const auto user = item.find("user");
    if (user != item.end() && user->is_object()) {
      tone.creator = text(*user, "display_name");
      if (tone.creator.empty()) tone.creator = text(*user, "username");
    }
    const auto images = item.find("images");
    if (images != item.end() && images->is_array() && !images->empty() && images->front().is_string()) {
      auto image = images->front().get<std::string>();
      if (isArtworkUrl(image))
        tone.artwork = std::move(image);
    }
    tone.downloads = count("downloads_count");
    // The model picker requests A2 for NAM, so the card should count the same set.
    const auto a2Models = item.find("a2_models_count");
    tone.hasA2Models = tone.format == "nam" && count("a2_models_count") > 0;
    tone.modelCount = count(tone.format == "nam" && a2Models != item.end() &&
                                    a2Models->is_number_integer()
                                ? "a2_models_count" : "models_count");
    result.tones.push_back(std::move(tone));
    if (result.tones.size() == 10) break;
  }
  return result;
}

inline CatalogResult fetchCatalogTones(pulp::runtime::BackgroundJobContext& job,
                                       std::string_view query, int page, std::string_view accessToken,
                                       std::string_view gear = {}) {
  const auto response = catalogRequest(job, catalogRoute(!accessToken.empty(), query, page, gear), {}, accessToken);
  if (!response.ok()) {
    if (!job.is_cancelled())
      pulp::runtime::log_warn("TONE3000 catalog request failed (HTTP {}): {}",
                              response.status_code, response.error);
    if (response.status_code == 401)
      return {.error = "Sign in to search TONE3000", .needsSignIn = true};
    return {{}, query.empty() ? "Could not load trending tones" : "Could not search TONE3000"};
  }
  return parseCatalogTones(response.body);
}

struct CatalogToneInfo {
  std::string description;
  std::string creator;
  std::array<int, 3> counts{};
  std::string url;
  std::string error;
  bool needsSignIn = false;
};

inline CatalogToneInfo parseCatalogToneInfo(std::string_view body, int toneId) {
  const auto document = nlohmann::json::parse(body, nullptr, false);
  if (!document.is_object()) return {.error = "Could not read tone details"};
  const auto id = document.find("id");
  if (id == document.end() || !id->is_number_integer() || *id != toneId)
    return {.error = "Could not read tone details"};

  const auto text = [](const nlohmann::json& object, const char* key) {
    const auto field = object.find(key);
    return field != object.end() && field->is_string() ? field->get<std::string>() : std::string{};
  };
  auto creator = std::string{};
  const auto user = document.find("user");
  if (user != document.end() && user->is_object()) {
    creator = text(*user, "display_name");
    if (creator.empty()) creator = text(*user, "username");
  }
  const auto count = [&](const char* key) {
    const auto field = document.find(key);
    if (field == document.end() || !field->is_number_integer()) return 0;
    return static_cast<int>(std::clamp(field->get<std::int64_t>(), std::int64_t{0},
                                       std::int64_t{1000000000}));
  };
  const auto a2Models = document.find("a2_models_count");
  const bool hasA2Count = text(document, "format") == "nam" &&
                         a2Models != document.end() && a2Models->is_number_integer();
  auto url = text(document, "url");
  if (!isCatalogToneUrl(url)) url.clear();
  return {.description = text(document, "description"), .creator = std::move(creator),
          .counts = {count("downloads_count"), count("favorites_count"),
                     count(hasA2Count ? "a2_models_count" : "models_count")},
          .url = std::move(url)};
}

inline CatalogToneInfo fetchCatalogToneInfo(pulp::runtime::BackgroundJobContext& job,
                                            int toneId, std::string_view token) {
  if (toneId <= 0) return {.error = "Could not read tone details"};
  if (token.empty()) return {.needsSignIn = true};
  const auto response = catalogRequest(job, "/api/v1/tones/" + std::to_string(toneId), {}, token);
  if (response.status_code == 401) return {.needsSignIn = true};
  if (!response.ok()) return {.error = "Failed to load tone details."};
  return parseCatalogToneInfo(response.body, toneId);
}

inline constexpr int catalogModelsPerPage = 10;

inline constexpr int catalogModelPickerLimit = 300;

inline CatalogResult parseCatalogModels(std::string_view body, std::string_view format, int page = 1,
                                        int pageSize = catalogModelsPerPage) {
  const auto document = nlohmann::json::parse(body, nullptr, false);
  if (!document.is_object() || !document.contains("data") || !document["data"].is_array())
    return {.error = "Could not read the model list"};
  CatalogResult result;
  if (document.contains("total_pages") && document["total_pages"].is_number_integer())
    result.totalPages = static_cast<int>(std::clamp(document["total_pages"].get<std::int64_t>(),
                                                   std::int64_t{1}, std::int64_t{100000}));
  pageSize = std::clamp(pageSize, 1, catalogModelPickerLimit);
  const int offset = (std::clamp(page, 1, 100000) - 1) * pageSize;
  const int rows = static_cast<int>(std::min<std::size_t>(document["data"].size(), pageSize));
  int position = offset;
  for (const auto& model : document["data"]) {
    if (++position > offset + rows) break;
    if (!model.is_object() || !model.contains("name") || !model["name"].is_string() ||
        !model.contains("model_url") || !model["model_url"].is_string())
      continue;
    auto url = model["model_url"].get<std::string>();
    if (!isCatalogDownloadUrl(url)) continue;
    const auto id = model.contains("id") && model["id"].is_number_integer()
        ? model["id"].get<std::int64_t>() : 0;
    if (id < 0 || id > INT32_MAX) continue;
    result.tones.push_back({model["name"].get<std::string>(), std::move(url), static_cast<int>(id), std::string(format)});
    result.tones.back().modelPosition = position;
    if (page == result.totalPages) result.tones.back().modelCount = offset + rows;
  }
  return result;
}

inline CatalogResult fetchCatalogModels(pulp::runtime::BackgroundJobContext& job,
                                        const CatalogTone& tone, int page, std::string_view token,
                                        int pageSize = catalogModelsPerPage) {
  pageSize = std::clamp(pageSize, 1, catalogModelPickerLimit);
  auto route = "/api/v1/models?tone_id=" + std::to_string(tone.id) +
               "&page=" + std::to_string(page) + "&page_size=" + std::to_string(pageSize);
  if (tone.format == "nam") route += "&architecture=2";
  const auto response = catalogRequest(job, route, {}, token);
  if (response.status_code == 401)
    return {.error = "Sign in to browse models", .needsSignIn = true};
  if (!response.ok()) return {.error = "Could not load models"};
  return parseCatalogModels(response.body, tone.format, page, pageSize);
}

template <class FetchPage>
CatalogResult collectCatalogModelPages(FetchPage fetchPage) {
  auto result = fetchPage(1);
  if (!result.error.empty() || result.needsSignIn) return result;
  for (int page = 2; page <= result.totalPages; ++page) {
    auto next = fetchPage(page);
    if (!next.error.empty() || next.needsSignIn) return next;
    result.totalPages = next.totalPages;
    for (auto& model : next.tones) result.tones.push_back(std::move(model));
  }
  if (!result.tones.empty()) {
    const int modelCount = result.tones.back().modelCount;
    for (auto& model : result.tones) model.modelCount = modelCount;
  }
  return result;
}

struct CatalogModelStep {
  CatalogTone model;
  int page;
};

// Return the neighbor on the supplied page. A boundary moves to the wrapped
// adjoining page, which the caller fetches before selecting its endpoint.
inline std::optional<CatalogModelStep> catalogModelNeighbor(
    const CatalogResult& current, int modelId, int page, int direction, int& adjoiningPage) {
  const auto active = std::find_if(current.tones.begin(), current.tones.end(),
      [modelId](const CatalogTone& model) { return model.id == modelId; });
  if (active == current.tones.end()) return {};
  if (direction > 0 && std::next(active) != current.tones.end()) return CatalogModelStep{*std::next(active), page};
  if (direction < 0 && active != current.tones.begin()) return CatalogModelStep{*std::prev(active), page};
  if (current.totalPages == 1) {
    const auto& model = direction > 0 ? current.tones.front() : current.tones.back();
    if (model.id == modelId) return {};
    return CatalogModelStep{model, page};
  }
  adjoiningPage = direction > 0 ? (page == current.totalPages ? 1 : page + 1)
                               : (page == 1 ? current.totalPages : page - 1);
  return {};
}

inline pulp::runtime::BackgroundJobService& catalogJobs() {
  static pulp::runtime::BackgroundJobService service;
  return service;
}

}  // namespace t3k
