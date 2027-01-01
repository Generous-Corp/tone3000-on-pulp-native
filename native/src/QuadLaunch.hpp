#pragma once

// Command line of the Standalone. The default, with no four-lane option, is
// unchanged: one processor, CPU, the same Login and Logout. Four lanes are an
// explicit opt-in chosen with --a2-lanes 4, so a live tester starts it
// deliberately. Any other lane count is refused, never rounded.

#include <array>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace t3k {

struct LaunchOptions {
  bool upstream = false;
  bool lanesSupport = false;
  std::filesystem::path model, cabinet;
  std::size_t lanes = 1;
  std::size_t heardLane = 0;
  std::array<std::filesystem::path, 4> laneModel, laneCabinet;
  std::optional<bool> gpu;
  std::optional<bool> fullTier;
  std::filesystem::path fixture, evidenceDirectory;
  std::string fixtureSha256;  // Optional: refuse a fixture whose bytes differ.
  double warmupSeconds = 10.0;
  std::string error;  // Non-empty: refuse to start.

  bool quad() const noexcept { return lanes == 4; }
  // The Standalone restores and saves the plug-in state it keeps for the ordinary app. Four-lane
  // mode does neither: a session must start from its launch options, never from a previous
  // model, tier or GPU setting, and must not overwrite what the ordinary app saved. The default
  // single-processor Standalone is unchanged.
  bool persistsPluginState() const noexcept { return !quad(); }
};

inline LaunchOptions parseLaunch(const std::vector<std::string_view>& args) {
  LaunchOptions result;
  const auto fail = [&](std::string message) {
    result.error = std::move(message);
    return result;
  };
  if (args.size() == 1 && args[0] == "--upstream") {
    result.upstream = true;
    return result;
  }
  if (args.size() == 1 && args[0] == "--a2-lanes-support") {
    result.lanesSupport = true;
    return result;
  }
  bool quadOnly = false, lanesGiven = false;
  const auto number = [](std::string_view text, std::size_t& value) {
    if (text.empty() || text.size() > 3) return false;
    value = 0;
    for (const char c : text) {
      if (c < '0' || c > '9') return false;
      value = value * 10 + static_cast<std::size_t>(c - '0');
    }
    return true;
  };
  bool modelGiven = false, cabinetGiven = false;
  for (std::size_t i = 0; i < args.size(); i += 2) {
    const auto option = args[i];
    if (i + 1 >= args.size()) return fail("option " + std::string(option) + " needs a value");
    const std::string_view value = args[i + 1];
    std::size_t index = 0;
    if (option == "--model" && !modelGiven) {
      result.model = value;
      modelGiven = true;
    } else if (option == "--cabinet" && !cabinetGiven) {
      result.cabinet = value;
      cabinetGiven = true;
    } else if (option == "--a2-lanes" && !lanesGiven) {
      lanesGiven = true;
      if (value == "1") result.lanes = 1;
      else if (value == "4") result.lanes = 4;
      else return fail("--a2-lanes supports only 1 (the default) or 4, not " + std::string(value));
    } else if (option == "--a2-heard-lane") {
      quadOnly = true;
      if (!number(value, index) || index >= 4) return fail("--a2-heard-lane takes a lane from 0 to 3");
      result.heardLane = index;
    } else if (option == "--lane-model" || option == "--lane-cabinet") {
      // "--lane-model 2=/path/model.nam"
      quadOnly = true;
      const auto equals = value.find('=');
      if (equals == std::string_view::npos || !number(value.substr(0, equals), index) || index >= 4 ||
          equals + 1 >= value.size())
        return fail(std::string(option) + " takes <lane 0-3>=<file>");
      auto& target = option == "--lane-model" ? result.laneModel[index] : result.laneCabinet[index];
      if (!target.empty()) return fail(std::string(option) + " given twice for lane " + std::string(value.substr(0, equals)));
      target = value.substr(equals + 1);
    } else if (option == "--a2-gpu") {
      quadOnly = true;
      if (value != "on" && value != "off") return fail("--a2-gpu takes on or off");
      result.gpu = value == "on";
    } else if (option == "--a2-tier") {
      quadOnly = true;
      if (value != "lite" && value != "full") return fail("--a2-tier takes lite or full");
      result.fullTier = value == "full";
    } else if (option == "--a2-lane-fixture") {
      quadOnly = true;
      result.fixture = value;
    } else if (option == "--a2-lane-fixture-sha256") {
      quadOnly = true;
      if (value.size() != 64 || value.find_first_not_of("0123456789abcdef") != std::string_view::npos)
        return fail("--a2-lane-fixture-sha256 takes 64 lowercase hexadecimal digits");
      result.fixtureSha256 = value;
    } else if (option == "--a2-lane-evidence") {
      quadOnly = true;
      result.evidenceDirectory = value;
    } else if (option == "--a2-lane-warmup") {
      quadOnly = true;
      if (!number(value, index)) return fail("--a2-lane-warmup takes whole seconds");
      result.warmupSeconds = static_cast<double>(index);
    } else {
      return fail("unknown or repeated option " + std::string(option));
    }
  }
  if (quadOnly && !result.quad()) return fail("a four-lane option needs --a2-lanes 4");
  if (result.fixture.empty() != result.evidenceDirectory.empty())
    return fail("--a2-lane-fixture and --a2-lane-evidence are used together");
  return result;
}

}  // namespace t3k
