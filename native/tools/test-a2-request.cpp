#include <iostream>

#if T3K_HAS_A2_PROVIDER_API
#include "../src/A2GpuPreparation.hpp"
#include "A2Fixture.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {
using namespace t3k;
using namespace pulp::gpu_audio;

void require(bool ok, const char* message) {
  if (!ok) throw std::runtime_error(message);
}

void check(std::span<const uint8_t> bytes) {
  unsigned prepared = 0;
  const GpuNeuralCpuKernel cpu{
      .state = &prepared,
      .prepare = [](void* p) noexcept { ++*static_cast<unsigned*>(p); return true; },
      .process = [](void*, const float* in, float* out, std::uint32_t n) noexcept {
        std::copy_n(in, n, out);
      },
      .reset = [](void*) noexcept {}};
  GpuA2HostSetup host{};
  host.host_sample_rate = 48000;
  host.host_block_size = 128;
  host.min_callback_gap_ns = 128'000'000'000ULL / 48000;
  host.max_blocks_per_callback = 1;
  host.instances = 4;
  auto reject = [&](std::span<const uint8_t> input, double size, uint32_t slots, uint32_t inflight) {
    std::size_t index = SIZE_MAX;
    const auto result = makeA2Request(input, size, cpu, host, {}, slots, inflight, &index);
    require(!result && !result.model && result.error == GpuNeuralModelError::ShapeMismatch &&
                index == SIZE_MAX, "invalid request changed the selection or built a model");
  };
  reject({}, 0, 3, 3);
  reject(bytes, -0.1, 3, 3);
  reject(bytes, 1.1, 3, 3);
  reject(bytes, std::numeric_limits<double>::quiet_NaN(), 3, 3);
  reject(bytes, 0, 1, 1);
  reject(bytes, 0, 65, 3);
  reject(bytes, 0, 3, 0);
  reject(bytes, 0, 3, 4);
  require(!prepared, "invalid request prepared a kernel");
  for (double size : {0.0, 1.0}) {
    std::size_t index = SIZE_MAX;
    auto result = makeA2Request(bytes, size, cpu, host, {}, 3, 3, &index);
    require(result && index == static_cast<std::size_t>(size), "wrong selected sibling");
    GpuNeuralRealtimeNode::Config config;
    config.family = NeuralFamily::Custom;
    config.model = std::move(result.model);
    config.lead_blocks = config.max_inflight = 3;
    config.shadow_policy = GpuNeuralRealtimeNode::ShadowPolicy::Inline;
    GpuNeuralRealtimeNode node(std::move(config));
    const auto before = prepared;
    require(node.prepare() && prepared > before && node.cpu_fallback_prepared() &&
                !node.gpu_kernel_available(), "missing record must keep the CPU kernel");
    const auto status = node.a2_status();
    require(status.requested && !status.gpu_active && status.refusal == GpuA2Refusal::NoRecord &&
                explainA2Status(status).detail == explainA2Gpu("no_record").detail,
            "failed to preserve the SDK refusal");
    node.release();
  }
  require(explainA2Status({}).detail == explainA2Gpu("not_prepared").detail,
          "unprepared model appeared available");
  for (auto bad : {GpuA2Status{true, false, GpuA2Refusal::None},
                   GpuA2Status{true, true, GpuA2Refusal::NoRecord}})
    require(explainA2Status(bad).detail == explainA2Gpu("unknown").detail, "inconsistent status");
}
} // namespace

int main(int argc, char** argv) try {
  check(t3k::fixtures::a2SignalBytes());
  if (argc == 2) {
    std::ifstream file(argv[1], std::ios::binary);
    require(file.good(), "missing two-sibling model");
    const std::vector<std::uint8_t> original(std::istreambuf_iterator<char>{file}, {});
    check(original);
  } else require(argc == 1, "expected an optional Lite/Full container");
  std::cout << "A2 request and no-record CPU fallback passed for Lite and Full\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
#else
int main() {
  std::cout << "SKIP: SDK lacks the calibrated A2 provider API\n";
  return 77;
}
#endif
