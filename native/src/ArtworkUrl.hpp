#pragma once

#include <algorithm>
#include <string_view>

namespace t3k {

inline constexpr std::size_t artworkUrlLimit = 1024;

inline bool isArtworkUrl(std::string_view url) {
  constexpr std::string_view origin = "https://assets.tone3000.com/";
  return url.starts_with(origin) && url.size() > origin.size() &&
         url.size() <= artworkUrlLimit &&
         std::all_of(url.begin(), url.end(), [](unsigned char ch) {
           return ch > 32 && ch < 127 && ch != '\\';
         });
}

}  // namespace t3k
