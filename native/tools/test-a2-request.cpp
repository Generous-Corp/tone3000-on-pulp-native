#include <iostream>

#if T3K_HAS_A2_PROVIDER_API
#include "../src/A2GpuPreparation.hpp"
#include "A2Fixture.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <string_view>
#include <cstring>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {
using namespace t3k;
using namespace pulp::gpu_audio;

void require(bool ok, const char* message) {
  if (!ok) throw std::runtime_error(message);
}

template <class Refusal>
void checkStatus() {
  const auto verify = [](Refusal reason, std::string_view name) {
    const auto actual = explainA2Status({true, reason == Refusal::None, reason});
    const auto expected = explainA2Gpu(name);
    require(actual.detail == expected.detail && actual.summary == expected.summary,
            "requested status lost the SDK explanation");
    require((reason == Refusal::None) == (actual.detail.empty() && actual.summary.empty()),
            "only active delivery should have no refusal");
  };
  verify(Refusal::None, "none");
  verify(Refusal::NoRecord, "no_record");
  verify(Refusal::UnreadableRecord, "unreadable_record");
  verify(Refusal::SyntheticRecord, "synthetic_record");
  verify(Refusal::WrongModelOrSlots, "wrong_model_or_slots");
  verify(Refusal::WrongSdkBuild, "wrong_sdk_build");
  verify(Refusal::WrongDawnRevision, "wrong_dawn_revision");
  verify(Refusal::WrongHardwareModel, "wrong_hardware_model");
  verify(Refusal::WrongMacosBuild, "wrong_macos_build");
  verify(Refusal::HostCellNotMeasured, "host_cell_not_measured");
  verify(Refusal::MoreInstancesThanMeasured, "more_instances_than_measured");
  verify(Refusal::TooFewSamples, "too_few_samples");
  verify(Refusal::FailedCell, "failed_cell");
  verify(Refusal::NoCallbackTiming, "no_callback_timing");
  verify(Refusal::DeadlineTooTight, "deadline_too_tight");
  verify(Refusal::WrongGpu, "wrong_gpu");
  verify(Refusal::ProviderUnavailable, "provider_unavailable");
  verify(Refusal::ProviderDisabled, "provider_disabled");
  verify(Refusal::DeadlineMissed, "deadline_missed");
  verify(Refusal::DeliveryStopped, "delivery_stopped");
  verify(Refusal::NotPrepared, "not_prepared");
  if constexpr (requires { Refusal::NoWorkerPriority; })
    verify(Refusal::NoWorkerPriority, "no_worker_priority");
}

template <class Host>
void checkPayload(std::span<const uint8_t> bytes, const GpuNeuralCpuKernel& cpu, Host host, bool full) {
  const auto index = static_cast<std::size_t>(full);
  const auto selected = importA2Model(bytes, full ? 1.0 : 0.0);
  require(selected && selected->index == index, "missing expected sibling");
  const auto root = nlohmann::json::parse(bytes.begin(), bytes.end());
  const auto weights = root.at("config").at("submodels").at(index).at("model").at("weights")
                           .get<std::vector<float>>();
  const auto digest = pulp::runtime::sha256_hex(bytes.data(), bytes.size());
  const auto slots = full ? 7u : 5u;
  const auto inflight = full ? 4u : 2u;
  host.host_sample_rate = full ? 44100 : 96000;
  host.host_block_size = full ? 128 : 64;
  host.instances = full ? 4 : 1;
  host.min_callback_gap_ns = full ? 2'899'901 : 2'660'087;
  host.max_blocks_per_callback = full ? 2 : 1;
  if constexpr (requires { host.steady_callback_gap_ns; })
    host.steady_callback_gap_ns = full ? 2'899'901 : 665'000;

  // Test the lifetime and identity of an opaque handle without constructing
  // a calibration or permitting the SDK to access a synthetic object.
  const std::shared_ptr<void> token = std::make_shared<std::max_align_t>();
  const GpuA2CalibrationResult calibration{
      std::static_pointer_cast<const GpuA2Calibration>(token), GpuA2Refusal::None};
  std::size_t published = SIZE_MAX;
  unsigned calls = 0;
  const auto observe = [&](const GpuNeuralModelRequest& request) {
    ++calls;
    require(request.family == NeuralFamily::Custom && request.block_size == 128 &&
                !request.wavenet_gpu && request.channel_kernels.size() == 1 &&
                request.channel_kernels.data() == &cpu, "wrong kernel routing");
    const auto& m = request.manifest;
    require(m.model_id == a2TierId(*selected) && m.architecture == "nam.wavenet" &&
                m.model_version == "0.7.0" && m.artifact_id == digest && m.artifact_sha256 == digest &&
                m.artifact_size_bytes == bytes.size() && m.sample_rate_hz == 48000 &&
                m.license == "unspecified" && m.runtime == "nam" && !m.redistributable && m.local_research,
            "wrong model or artifact identity");
    const auto* session = request.a2_gpu;
    require(session && session->kind == (full ? GpuA2Kind::Full : GpuA2Kind::Lite) &&
                session->sample_rate == 48000 && session->block_size == 128 &&
                session->slots == slots && request.gpu_max_inflight == inflight, "wrong session limits");
    require(session->weights.size() == weights.size() &&
                std::memcmp(session->weights.data(), weights.data(), session->weights.size_bytes()) == 0,
            "wrong sibling weight bytes");
    const auto& received = request.a2_calibration;
    require(received.calibration && received.calibration == calibration.calibration &&
                received.refusal == GpuA2Refusal::None, "lost supplied calibration");
    const Host& timing = request.a2_host;
    require(timing.host_sample_rate == host.host_sample_rate && timing.host_block_size == host.host_block_size &&
                timing.instances == host.instances && timing.min_callback_gap_ns == host.min_callback_gap_ns &&
                timing.max_blocks_per_callback == host.max_blocks_per_callback, "wrong host schedule");
    if constexpr (requires { timing.steady_callback_gap_ns; })
      require(timing.steady_callback_gap_ns == host.steady_callback_gap_ns, "wrong steady callback gap");
    return GpuNeuralModelResult{{}, GpuNeuralModelError::UnsupportedBackend};
  };
  const auto result = makeA2Request(bytes, full ? 1.0 : 0.0, cpu, host, calibration,
                                    slots, inflight, &published, observe);
  require(calls == 1 && !result && result.error == GpuNeuralModelError::UnsupportedBackend &&
              published == SIZE_MAX, "factory refusal published a selection or changed its error");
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
    checkPayload(bytes, cpu, host, size == 1.0);
    std::size_t index = SIZE_MAX;
    std::string modelId, artifactSha;
    auto result = makeA2Request(bytes, size, cpu, host, {}, 3, 3, &index,
                                &pulp::gpu_audio::make_gpu_neural_model, &modelId, &artifactSha);
    const auto selected = importA2Model(bytes, size);
    require(result && selected && index == static_cast<std::size_t>(size) &&
                modelId == a2TierId(*selected) &&
                artifactSha == pulp::runtime::sha256_hex(bytes.data(), bytes.size()),
            "wrong selected sibling or uncached capture identity");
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
  checkStatus<GpuA2Refusal>();
  check(t3k::fixtures::a2SignalBytes());
  if (argc == 2) {
    std::ifstream file(argv[1], std::ios::binary);
    require(file.good(), "missing two-sibling model");
    const std::vector<std::uint8_t> original(std::istreambuf_iterator<char>{file}, {});
    check(original);
  } else require(argc == 1, "expected an optional Lite/Full container");
  std::cout << "A2 request payload, status mapping and no-record CPU fallback passed for Lite and Full\n";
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
