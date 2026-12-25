#include "../src/GpuEligibility.hpp"

#include <cassert>
#include <string>

using t3k::GpuEligibility;

int main() {
  assert(t3k::inspectGpuEligibility({}) == GpuEligibility::Empty);
  const std::string a1 = R"({"architecture":"WaveNet","version":"0.5.1","config":{"in_channels":1,"out_channels":1}})";
  const std::string a2 = R"({"architecture":"WaveNet","version":"0.5.1","config":{"head":{},"in_channels":1,"out_channels":1}})";
  const std::string other = R"({"architecture":"LSTM","version":"0.5.1","config":{}})";
  assert(t3k::inspectGpuEligibility({reinterpret_cast<const uint8_t*>(a1.data()), a1.size()}) == GpuEligibility::Eligible);
  assert(t3k::inspectGpuEligibility({reinterpret_cast<const uint8_t*>(a2.data()), a2.size()}) == GpuEligibility::A2);
  assert(t3k::inspectGpuEligibility({reinterpret_cast<const uint8_t*>(other.data()), other.size()}) == GpuEligibility::NonWaveNet);
  assert(std::string(t3k::gpuEligibilityText(GpuEligibility::A2)) == "A2 WaveNet models use CPU audio");
  return 0;
}
