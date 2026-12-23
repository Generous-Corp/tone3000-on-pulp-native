#pragma once

#include <pulp/platform/special_dir.hpp>

#include <string>
#include <string_view>

namespace t3k {

inline constexpr std::string_view fullNamTierPreference = "fullNamTier";
inline constexpr std::string_view blockSizeControlPreference = "showBlockSizeControl";
inline constexpr std::string_view blockNormalizeControlPreference = "showBlockNormalizeControl";
inline constexpr std::string_view pitchControlPreference = "showPitchControl";

inline std::string editorPreferencesPath() {
  const auto config = pulp::platform::special_dir(pulp::platform::SpecialDir::config);
  return config.empty() ? std::string{} :
      (config / "TONE3000 on Pulp" / "Editor Settings.json").string();
}

}  // namespace t3k
