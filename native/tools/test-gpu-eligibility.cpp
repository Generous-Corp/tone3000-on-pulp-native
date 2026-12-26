#include "../src/GpuEligibility.hpp"

#include <iostream>
#include <string>

using t3k::GpuEligibility;

int main() {
  const auto check = [](std::string_view json, GpuEligibility expected) {
    const auto actual = t3k::inspectGpuEligibility({reinterpret_cast<const uint8_t*>(json.data()), json.size()});
    if (actual != expected) {
      std::cerr << "Unexpected eligibility: " << static_cast<int>(actual) << '\n';
      return false;
    }
    return true;
  };
  const std::string a1 = R"({"architecture":"WaveNet","version":"0.5.1","config":{"layers":[{"input_size":1,"condition_size":1,"channels":1,"kernel_size":1,"head_size":1,"head_bias":false,"activation":"Tanh","dilations":[1]}]},"weights":[0,0,0,0,0,0,0,1]})";
  auto malformed = nlohmann::json::parse(a1);
  malformed["weights"].erase(0);
  auto wrongRate = nlohmann::json::parse(a1);
  wrongRate["sample_rate"] = 44100;
  auto gated = nlohmann::json::parse(a1);
  gated["config"]["layers"][0]["gated"] = true;
  const bool passed = check({}, GpuEligibility::Empty) &&
      check(a1, GpuEligibility::Eligible) &&
      check(malformed.dump(), GpuEligibility::UnsupportedShape) &&
      check(gated.dump(), GpuEligibility::UnsupportedShape) &&
      check(wrongRate.dump(), GpuEligibility::UnsupportedRate) &&
      check(R"({"architecture":"SlimmableContainer","version":"0.7.0"})", GpuEligibility::A2) &&
      check(R"({"architecture":"LSTM","version":"0.5.1"})", GpuEligibility::NonWaveNet) &&
      check("invalid", GpuEligibility::UnsupportedShape);
  if (passed) std::cout << "GPU eligibility: 8 cases passed\n";
  return passed ? 0 : 1;
}
