// Runs the shipped createA2() and transportStatus() without a GPU or an
// approval record. This file compiles GpuNam.hpp a second time, against an SDK
// node that reports a running provider and a transport whose first status reads
// can miss. Everything else is the real SDK. The other namespace keeps this
// copy apart from the one in the processor library.
#include <NAM/dsp.h>
#include <NAM/get_dsp.h>
#include <NAM/slimmable.h>
#include <json.hpp>
#include <iostream>
#include <pulp/gpu_audio/gpu_audio_transport.hpp>
#include <pulp/gpu_audio/gpu_neural_model.hpp>
#include <stdexcept>

void checkA2ProductionPath();

#if T3K_HAS_A2_PROVIDER_API
namespace pulp::gpu_audio {
struct ControlledNode : GpuNeuralRealtimeNode {
  using GpuNeuralRealtimeNode::GpuNeuralRealtimeNode;
  GpuA2Status a2_status() const noexcept { return {true, true, GpuA2Refusal::None}; }
  bool gpu_kernel_available() const noexcept { return true; }
};
struct ControlledTransport : GpuAudioTransport {
  static inline unsigned misses = 0, reads = 0;
  GpuAudioStatus status_snapshot() const noexcept {
    ++reads;
    if (!misses) return GpuAudioTransport::status_snapshot();
    --misses;
    return {};
  }
};
} // namespace pulp::gpu_audio

#define t3k t3k_controlled
#include "src/A2GpuPreparation.hpp"
#define GpuNeuralRealtimeNode ControlledNode
#define GpuAudioTransport ControlledTransport
#include "src/A2Host.hpp"
#undef GpuAudioTransport
#undef GpuNeuralRealtimeNode
#include "A2Fixture.hpp"

namespace {
using namespace t3k;
using namespace pulp::gpu_audio;

void check(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

std::unique_ptr<GpuNam> create(const std::vector<std::uint8_t>& bytes, nam::DSP& cpu,
                               A2Worker::Policy policy) {
  GpuA2HostSetup setup{};
  a2::prepareCallbackTiming(48000, A2Model::blockSize).applyTo(setup);
  setup.instances = 4;
  std::string_view problem;
  auto refusal = GpuA2Refusal::NotPrepared;
  auto node = GpuNam::createA2(bytes, 0, cpu, setup, {}, a2::providerConfig,
                               problem, refusal, nullptr, policy);
  check(node && refusal == GpuA2Refusal::None && problem.empty(), "createA2 refused a running provider");
  return node;
}
} // namespace

void checkA2ProductionPath() {
  const auto bytes = fixtures::a2SignalBytes();
  auto cpu = nam::get_dsp(nlohmann::json::parse(bytes));
  cpu->Reset(48000, A2Model::blockSize);
  dynamic_cast<nam::SlimmableModel&>(*cpu).SetSlimmableSize(0);
  check(create(bytes, *cpu, [](std::uint64_t) noexcept { return false; })->a2WorkerMode() ==
            A2WorkerMode::sdk_fallback,
        "createA2 did not report the SDK worker after a refused priority");
  auto node = create(bytes, *cpu, A2Worker::setTimeConstraint);
#if defined(__APPLE__)
  check(node->a2WorkerMode() == A2WorkerMode::realtime, "createA2 did not start the A2 worker");
#endif
  // One missed read is repeated once. A second miss stays unknown.
  for (const unsigned misses : {0u, 1u, 2u}) {
    ControlledTransport::misses = misses;
    ControlledTransport::reads = 0;
    const auto status = node->transportStatus();
    check(ControlledTransport::reads == (misses ? 2 : 1), "wrong number of transport status reads");
    check((status.selected_engine == GpuAudioEngine::Unknown) == (misses == 2),
          misses == 1 ? "a missed status read was not repeated" : "wrong engine after the status reads");
  }
  std::cout << "a2_production_path=1 simulated_provider=1 status_misses=0,1,2\n";
}
#else
void checkA2ProductionPath() {}
#endif
