// Runs the shipped createA2() and transportStatus() without a GPU or an
// approval record. This file compiles GpuNam.hpp a second time, against an SDK
// node that reports a running provider and a transport whose first status reads
// can miss. Everything else is the real SDK. The other namespace keeps this
// copy apart from the one in the processor library.
#include <NAM/dsp.h>
#include <NAM/get_dsp.h>
#include <NAM/slimmable.h>
#include <json.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <iostream>
#include <pulp/gpu_audio/gpu_audio_transport.hpp>
#include <pulp/gpu_audio/gpu_neural_model.hpp>
#include <stdexcept>
#include <thread>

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
#include "src/A2Worker.hpp"
namespace t3k {
// Detect a join left to member destruction. The test uses the real worker,
// including its final call into the enclosing GpuNam.
struct ObservedWorker : A2Worker {
  static inline unsigned stillRunning = 0;
  ~ObservedWorker() { stillRunning += active(); }
};
} // namespace t3k
#define A2Worker ObservedWorker
#define GpuNeuralRealtimeNode ControlledNode
#define GpuAudioTransport ControlledTransport
#include "src/A2Host.hpp"
#undef A2Worker
#undef GpuAudioTransport
#undef GpuNeuralRealtimeNode
#include "A2Fixture.hpp"

namespace t3k {
struct NamStageTestAccess {
  static std::unique_ptr<GpuNam> createA1(const std::vector<std::uint8_t>& bytes, nam::DSP& cpu, bool run,
                                          A2Worker::Policy policy) {
    std::string_view problem;
    auto node = GpuNam::create(bytes, cpu, problem, GpuNam::ShadowPolicy::Worker, run, nullptr,
                               false, GpuNam::latency / GpuNam::blockSize - 1, policy);
    if (!node || !problem.empty()) throw std::runtime_error("create refused a running provider");
    return node;
  }
  static bool ownWorkerRuns(const GpuNam& node) { return node.worker_.active(); }
  static bool post(GpuNam& node) { return node.worker_.post(); }
  static auto transport(const GpuNam& node) { return node.transport_.stats(); }
};
} // namespace t3k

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

bool eventually(auto condition) {
  for (int i = 0; i < 5000 && !condition(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  return condition();
}

// An A1 stream runs on our thread too, or on the SDK's when macOS refuses the
// policy. Either one must serve each block, and neither counts as an A2 worker.
void checkA1Worker() {
  const auto bytes = fixtures::a1Bytes([](const std::vector<std::uint8_t>& candidate) {
    return describeGpuModel(candidate).eligibility == GpuEligibility::Eligible;
  });
  const auto run = [&](bool worker, A2Worker::Policy policy) {
    auto cpu = nam::get_dsp(nlohmann::json::parse(bytes));
    cpu->ResetAndPrewarm(48000, A2Model::blockSize);
    auto node = NamStageTestAccess::createA1(bytes, *cpu, worker, policy);
    const auto mode = node->workerMode();
    check(NamStageTestAccess::ownWorkerRuns(*node) == (mode == A2WorkerMode::realtime) &&
              eventually([&] {
                return NamStageTestAccess::transport(*node).worker_interactive_qos ==
                       (mode == A2WorkerMode::sdk_fallback);
              }),
          "an A1 transport had no worker or two");
    check(node->a2WorkerMode() == A2WorkerMode::none && a2::Host{}.status(node.get()).worker == A2WorkerMode::none,
          "an A1 stream counted as an A2 worker");
    check(node->latencySamples() == GpuNam::latency, "the worker changed the A1 latency");
    GpuRigProtection protection;
    unsigned sent = 0;
    const auto serve = [&] {
      std::array<NAM_SAMPLE, A2Model::blockSize> input{}, output{};
      input.fill(0.1f);
      node->processBlock(input.data(), output.data(), A2Model::blockSize, protection);
      ++sent;
      // Wait for the work, not the clock, so a busy Mac cannot fail this.
      return !worker || eventually([&] { return NamStageTestAccess::transport(*node).produced_blocks >= sent; });
    };
    for (unsigned block = 0; block < 40; ++block) check(serve(), "a worker did not serve an A1 block");
    if (mode == A2WorkerMode::realtime) {
      // An idle thread looks again only after 250 ms. A post must wake it. The
      // best of three keeps one late wake-up on a busy Mac from failing this.
      auto fastest = std::chrono::steady_clock::duration::max();
      for (int i = 0; i < 3; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        const auto start = std::chrono::steady_clock::now();
        check(serve(), "an idle worker did not serve an A1 block");
        fastest = std::min(fastest, std::chrono::steady_clock::now() - start);
      }
      check(fastest < std::chrono::milliseconds(100), "an A1 block did not wake its idle worker");
    }
    if (!worker) check(!NamStageTestAccess::transport(*node).produced_blocks, "a transport ran without a worker");
    node->stopWorker();
    check(!NamStageTestAccess::ownWorkerRuns(*node), "the A1 worker outlived its transport");
    return mode;
  };
  check(run(true, [](std::uint64_t) noexcept { return false; }) == A2WorkerMode::sdk_fallback,
        "a refused time constraint did not leave A1 on the SDK worker");
  check(run(false, A2Worker::setTimeConstraint) == A2WorkerMode::none, "a test without a worker got one");
#if defined(__APPLE__)
  check(run(true, A2Worker::setTimeConstraint) == A2WorkerMode::realtime, "A1 did not start the real-time worker");
#endif
  std::cout << "a1_worker_selection=3 simulated_provider=1 simulated_refusal=1\n";
}
} // namespace

void checkA2ProductionPath() {
  checkA1Worker();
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
  // A direct reset, as on reprepare or release, skips the retired-node path.
  node.reset();
  check(!ObservedWorker::stillRunning, "GpuNam left its worker running into member destruction");
#if defined(__APPLE__)
  for (unsigned round = 0; round < 8; ++round) {
    node = create(bytes, *cpu, [](std::uint64_t) noexcept { return true; });
    check(NamStageTestAccess::ownWorkerRuns(*node), "accepted worker did not start");
    bool posted = true;
    std::thread producer([&] {
      for (unsigned i = 0; i < 128; ++i) posted &= NamStageTestAccess::post(*node);
    });
    producer.join(); // No post is allowed to race a control-thread stop.
    check(posted, "worker refused a post before quiescence");
    if (round % 2) {
      node->stopWorker();
      node->stopWorker();
      check(!NamStageTestAccess::post(*node), "retired worker accepted a post");
    }
    node.reset();
    check(!ObservedWorker::stillRunning, "restarted worker outlived its owning node");
  }
#endif
  std::cout << "a2_production_path=1 simulated_provider=1 status_misses=0,1,2\n";
}
#else
void checkA2ProductionPath() {}
#endif
