// The A2 worker thread without a GPU: policy, hand-over, idling and teardown.
#include "A2Worker.hpp"

#include <pulp/gpu_audio/gpu_audio_node.hpp>
#include <pulp/gpu_audio/gpu_audio_transport.hpp>

#include <array>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr unsigned q = 128;
constexpr std::uint64_t blockNs = 1'000'000'000ULL * q / 48000;

void check(bool ok, const char* detail) {
  if (!ok) throw std::runtime_error(detail);
}

template <typename Done>
bool eventually(Done&& done) {
  for (const auto end = Clock::now() + 5s; Clock::now() < end; std::this_thread::sleep_for(1ms))
    if (done()) return true;
  return done();
}

struct Probe {
  std::atomic<unsigned> steps{0};
  std::atomic<bool> realtime{false}, wrongThread{false};
  std::atomic<unsigned> accepted{0}, seen{0};
  const std::thread::id control = std::this_thread::get_id();

  static void step(void* raw) noexcept {
    auto& probe = *static_cast<Probe*>(raw);
    if (std::this_thread::get_id() == probe.control) probe.wrongThread = true;
    thread_time_constraint_policy_data_t policy{};
    mach_msg_type_number_t count = THREAD_TIME_CONSTRAINT_POLICY_COUNT;
    boolean_t isDefault = FALSE;
    if (thread_policy_get(pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY,
                          reinterpret_cast<thread_policy_t>(&policy), &count, &isDefault) == KERN_SUCCESS)
      probe.realtime = !isDefault && policy.computation && policy.computation * 7 <= policy.period &&
                       policy.constraint < policy.period;
    probe.seen = probe.accepted.load();
    ++probe.steps;
  }
};

bool refuse(std::uint64_t) noexcept { return false; }

void refusalAndRestart() {
  Probe probe;
  t3k::A2Worker worker;
  check(!worker.post(), "a worker without a thread took a post");
  worker.stop();
  check(!worker.start(0) && !worker.start(blockNs, nullptr) && !worker.start(blockNs, refuse) &&
            !worker.active(), "refused worker reported a thread");
  worker.begin(&probe, Probe::step);
  // The SDK's worker runs now. Posts must not pile up on ours.
  for (int i = 0; i < 1000; ++i) check(!worker.post(), "a refused worker took a post");
  std::this_thread::sleep_for(10ms);
  check(!probe.steps, "refused worker ran a step");
  for (int round = 0; round < 20; ++round) {
    // Release before the first step, then a full life on the same object.
    check(worker.start(blockNs) && worker.active() && !worker.start(blockNs), "worker did not start once");
    worker.stop();
    const auto before = probe.steps.load();
    check(worker.start(blockNs), "worker did not restart");
    worker.begin(&probe, Probe::step);
    check(worker.post(), "a running worker refused a post");
    worker.stop();
    check(!worker.active() && !worker.post() && probe.steps > before, "stopped worker skipped its last step");
  }
  check(probe.realtime && !probe.wrongThread, "worker lost its time constraint or ran on the caller");
}

// Use a test policy here so stress runs exercise publication and join without
// requesting real-time priority for thousands of short-lived threads.
void publishAndStop() {
  struct Context {
    unsigned generation = 0;
    unsigned observed = 0;
    unsigned calls = 0;
  };
  const auto accept = +[](std::uint64_t) noexcept { return true; };
  t3k::A2Worker worker;
  std::array<Context, 2> contexts{};
  for (unsigned i = 1; i <= 2048; ++i) {
    auto& current = contexts[i % 2];
    current = {i};
    if (i % 16 == 0) {
      check(!worker.start(blockNs, refuse) && !worker.active() && !worker.post(),
            "refused worker kept a previous admission");
    }
    check(worker.start(blockNs, accept), "worker did not start with test policy");
    if (i % 17 == 0) {
      worker.stop();
      check(!current.calls, "worker ran before begin");
      continue;
    }
    // State prepared after start must reach the worker before the first step.
    current.generation = i + 2048;
    worker.begin(&current, [](void* raw) noexcept {
      auto& context = *static_cast<Context*>(raw);
      context.observed = context.generation;
      ++context.calls;
    });
    check(worker.post(), "accepted worker refused a post");
    worker.stop();
    check(current.calls && current.observed == i + 2048 && !worker.post(),
          "restart lost the callback or used the previous context");
  }
}

void idleWithoutSpinning() {
  Probe probe;
  t3k::A2Worker worker;
  check(worker.start(blockNs), "worker did not start");
  worker.begin(&probe, Probe::step);
  check(eventually([&] { return probe.steps > 0; }), "worker never took its first step");
  // It looks again for eight blocks after the last post, then only waits.
  check(eventually([&] {
    const auto before = probe.steps.load();
    std::this_thread::sleep_for(100ms);
    return probe.steps - before <= 1;
  }), "worker never went idle");
  const auto idle = probe.steps.load();
  check(idle <= 40, "worker polled for longer than eight blocks");
  std::this_thread::sleep_for(1s);
  check(probe.steps - idle <= 6, "idle worker kept polling");
  // One post is enough, and a burst coalesces instead of running once each.
  const auto before = probe.steps.load();
  for (int i = 0; i < 500; ++i) worker.post();
  std::this_thread::sleep_for(200ms);
  check(probe.steps > before && probe.steps - before < 100, "posts were lost or replayed one by one");
  probe.accepted = 7;
  const auto stop = Clock::now();
  worker.stop();
  check(probe.seen == 7 && Clock::now() - stop < 200ms, "stop waited for the idle timer or lost the last input");
}

// Staged node: the transport's public pump() is the same call for every node.
struct Doubler final : pulp::gpu_audio::GpuAudioNode {
  pulp::gpu_audio::GpuAudioNodeDescriptor descriptor() const override {
    return {.name = "doubler", .input_channels = 1, .output_channels = 1, .block_size = q,
            .sample_rate = 48000, .latency_blocks = 5};
  }
  bool prepare() override { return true; }
  void process_block(const pulp::audio::BufferView<const float>& in, pulp::audio::BufferView<float>& out,
                     std::uint32_t n) override {
    for (std::uint32_t i = 0; i < n; ++i) out.channel_ptr(0)[i] = 2 * in.channel_ptr(0)[i];
  }
};

struct Instance {
  Doubler node;
  pulp::gpu_audio::GpuAudioTransport transport;
  t3k::A2Worker worker; // Same order as GpuNam: joins before the transport.

  Instance() {
    check(worker.start(blockNs) &&
              transport.prepare(&node, {.ring_blocks = 8, .run_worker_thread = false, .wake_on_write = true}),
          "instance did not prepare");
    worker.begin(&transport, [](void* raw) noexcept {
      static_cast<pulp::gpu_audio::GpuAudioTransport*>(raw)->pump();
    });
  }

  float block(float value) {
    std::array<float, q> in{}, out{};
    in.fill(value);
    const float* source[]{in.data()};
    float* target[]{out.data()};
    pulp::audio::BufferView<const float> input(source, 1, q);
    pulp::audio::BufferView<float> output(target, 1, q);
    transport.process(input, output, q);
    worker.post();
    return out[0];
  }
};

// At 44.1 kHz a callback of 128 frames sometimes brings two model blocks, and
// one of 64 frames often none. The model block stays 128 samples at 48 kHz.
void resampledCallbacks(unsigned frames) {
  Instance one;
  std::uint64_t arrived = 0, done = 0;
  unsigned none = 0, twice = 0;
  for (unsigned callback = 0; callback < 600; ++callback) {
    arrived += frames;
    const auto due = arrived * 160 / 147 / q;
    const auto blocks = due - done;
    none += blocks == 0;
    twice += blocks == 2;
    check(blocks <= 2, "unexpected callback schedule");
    for (; done < due; ++done)
      check(one.block(static_cast<float>(done + 1)) == (done < 5 ? 0.0f : 2.0f * (done - 4)),
            "a resampled callback lost or reordered a block");
    check(eventually([&] { return one.transport.stats().produced_blocks == due; }),
          "a callback's second block was not served");
  }
  check(frames == 128 ? twice > 40 && !none : none > 200 && !twice, "the 44.1 kHz callback mix was not exercised");
  check(!one.transport.stats().miss_blocks, "a resampled callback missed a block");
}

void severalInstances() {
  std::vector<std::unique_ptr<Instance>> all;
  for (int i = 0; i < 4; ++i) all.push_back(std::make_unique<Instance>());
  for (unsigned n = 0; n < 200; ++n) {
    for (std::size_t i = 0; i < all.size(); ++i) {
      const auto want = [&](unsigned k) { return static_cast<float>((k + 1) * (i + 1)); };
      const float got = all[i]->block(want(n));
      check(got == (n < 5 ? 0.0f : 2 * want(n - 5)), "worker lost, reordered or crossed a block");
    }
    // Wait for the work, not the clock, so a busy test Mac cannot fail this.
    check(eventually([&] {
      for (const auto& one : all)
        if (one->transport.stats().produced_blocks < n + 1) return false;
      return true;
    }), "a worker stopped pumping");
    // One instance leaves while the others play.
    if (n == 100) all.erase(all.begin() + 3);
  }
  for (const auto& one : all) {
    const auto stats = one->transport.stats();
    check(!stats.miss_blocks && !stats.input_dropped_frames && !stats.worker_interactive_qos,
          "the SDK worker ran beside ours, or a block was missed");
  }
}
} // namespace

int main() try {
  refusalAndRestart();
  publishAndStop();
  idleWithoutSpinning();
  resampledCallbacks(128);
  resampledCallbacks(64);
  severalInstances();
  std::cout << "A2 worker passed: time constraint, refusal, restart, idle, burst, stop, 44.1 kHz callbacks and four instances. No GPU.\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
