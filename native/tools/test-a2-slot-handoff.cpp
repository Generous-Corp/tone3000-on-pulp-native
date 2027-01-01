// Compile this and Processor.cpp together with T3K_TEST_A2_HANDOFF=1.
// Admission and the promoted transport use delayed CPU stand-ins. No
// calibration, ownership files, GPU or provider workers are involved.
// Observed hosts exercise the processor's actual control worker.
#if !defined(T3K_TEST_A2_HANDOFF) || !T3K_TEST_A2_HANDOFF
#error "This test needs its own Processor.cpp compiled with T3K_TEST_A2_HANDOFF"
#endif
#include "src/Processor.hpp"
#include "src/A2CaptureExport.hpp"
#include "src/A2ModelIdentity.hpp"
#include "src/GpuStatusText.hpp"
#include "src/A2GpuLease.hpp"
#include "tools/A2Fixture.hpp"
#include <pulp/audio/buffer.hpp>
#include <pulp/format/headless.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace {
thread_local int failNextCaptureAllocationPhase = 0;
thread_local int observeNextCaptureAllocationPhase = 0;
std::array<std::atomic<int>, 8> actualCaptureAllocationFailures{};
std::array<std::atomic<std::size_t>, 8> actualCaptureAllocationSizes{};
std::array<std::atomic<std::size_t>, 8> observedCaptureAllocationSizes{};
}

// Only this headless test binary replaces allocation. The capture worker arms
// this thread-local one-shot immediately before the targeted real allocation.
void* operator new(std::size_t size) {
  if (const int phase = std::exchange(failNextCaptureAllocationPhase, 0)) {
    actualCaptureAllocationSizes[phase].store(size, std::memory_order_relaxed);
    actualCaptureAllocationFailures[phase].fetch_add(1, std::memory_order_relaxed);
    throw std::bad_alloc();
  }
  if (const int phase = std::exchange(observeNextCaptureAllocationPhase, 0))
    observedCaptureAllocationSizes[phase].store(size, std::memory_order_relaxed);
  if (void* memory = std::malloc(size ? size : 1)) return memory;
  throw std::bad_alloc();
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }

namespace {
using Bytes = std::vector<std::uint8_t>;
using t3k::Processor;
static_assert(!std::is_invocable_v<decltype(&Processor::armA2Capture), Processor&,
                                   std::uint64_t, std::uint64_t>,
              "public manual arm must not accept a worker generation");
constexpr int delay = (t3k::a2::providerConfig.lead + 1) * t3k::GpuNam::blockSize;

void check(bool ok, const char* detail) {
  if (!ok) throw std::runtime_error(detail);
}

// A shadow worker with the SDK's bounded queue. It handles inputs in order,
// restarts after a gap, and can be held or slowed. Results keep their sequence.
struct LaggingShadow {
  using Block = std::array<float, t3k::GpuNam::blockSize>;
  std::unique_ptr<nam::DSP> dsp;
  std::deque<std::pair<unsigned, Block>> inputs;
  std::map<unsigned, Block> results;
  unsigned expected = 0, holdAt = 0, resumeAt = 0, perBlock = 1, drops = 0, lastDrop = 0, resyncs = 0, lastResync = 0;
  bool gpu = true;

  void push(unsigned sequence, const float* input) {
    if (inputs.size() == t3k::a2::providerConfig.ring) {
      ++drops;
      lastDrop = sequence;
    } else {
      std::copy_n(input, t3k::GpuNam::blockSize, inputs.emplace_back(sequence, Block{}).second.data());
    }
    if (sequence >= holdAt && sequence < resumeAt) return;
    for (unsigned done = 0; done < perBlock && !inputs.empty(); ++done, inputs.pop_front()) {
      const auto& [at, block] = inputs.front();
      if (at != expected) {
        dsp->ResetAndPrewarm(48000, t3k::GpuNam::blockSize);
        ++resyncs;
        lastResync = sequence;
      }
      expected = at + 1;
      std::array<NAM_SAMPLE, t3k::GpuNam::blockSize> in{}, out{};
      std::ranges::copy(block, in.begin());
      NAM_SAMPLE* source[]{in.data()};
      NAM_SAMPLE* target[]{out.data()};
      dsp->process(source, target, t3k::GpuNam::blockSize);
      auto& result = results[at];
      std::ranges::transform(out, result.begin(), [](auto x) { return static_cast<float>(x); });
    }
  }
};

struct Stream final : t3k::NamShadowObserver {
  bool taken = false;
  unsigned submitted = 0, missAt = 0, dropAt = 0, shadowAt = 0;
  unsigned shadowOnly = 0, offlineShadow = 0;
  bool timedShadow = false;
  void beforeA2ShadowBlock([[maybe_unused]] const t3k::NamBlockTiming& timing, bool offline) noexcept override {
    ++shadowOnly;
    if (offline) ++offlineShadow;
#if T3K_HAS_A2_PROVIDER_API
    timedShadow |= timing.callback_start_ns != 0;
#endif
  }
  std::uint64_t missMask = 1;  // Bit n misses submission missAt + n.
  std::atomic<bool>* revokeAfterSubmit = nullptr;
  std::unique_ptr<LaggingShadow> lagging;
  std::array<std::array<float, t3k::GpuNam::blockSize>, t3k::a2::providerConfig.lead> queue{};
  bool beforeProcess() noexcept override { return false; }
  void afterProcess() noexcept override {}
  std::atomic<bool>* lateAtStop = nullptr;
  unsigned workerStops = 0;
  void stoppingWorker() noexcept override {
    ++workerStops;
    if (auto* late = std::exchange(lateAtStop, nullptr)) late->store(true);
  }
  void startingTeardown() noexcept override {}
  void finishedTeardown() noexcept override;
};

struct Slots {
  std::array<Stream, t3k::A2GpuLease::capacity> streams{};
  unsigned live = 0, starts = 0, full = 0, attempts = 0, stops = 0;
  bool noRecord = false, failStart = false, refuse128 = false;
  std::function<void()> beforeFailedStart, duringStart, duringMeasure;
  bool simulateNext = false, simulateAll = false;
} slots;

void Stream::finishedTeardown() noexcept {
  taken = false;
  --slots.live;
  ++slots.stops;
}
} // namespace

namespace t3k {
void armCaptureAllocationFailureForTest(int phase) noexcept { failNextCaptureAllocationPhase = phase; }
int captureAllocationFailureCountForTest(int phase) noexcept {
  return actualCaptureAllocationFailures[phase].load(std::memory_order_relaxed);
}
std::size_t captureAllocationFailureSizeForTest(int phase) noexcept {
  return actualCaptureAllocationSizes[phase].load(std::memory_order_relaxed);
}
// Only the test control thread sets this hook. The callback never waits.
thread_local std::function<void(TestParkPoint)> parkPointHook;
void testParkPoint(TestParkPoint point) {
  if (parkPointHook) parkPointHook(point);
}

// Each admitted node has its own transport history, independent of the reserve.
bool submitTestA2Block(NamCpuKernelState& state, const float* input, float* wet) noexcept {
  auto& stream = *static_cast<Stream*>(state.observer);
  auto& slot = stream.queue[stream.submitted++ % stream.queue.size()];
  std::copy(slot.begin(), slot.end(), wet);
  processNamCpu(&state, input, slot.data(), GpuNam::blockSize);
  if (auto* active = std::exchange(stream.revokeAfterSubmit, nullptr))
    active->store(false, std::memory_order_relaxed);
  const auto after = stream.submitted - stream.missAt;
  bool missed = stream.missAt && stream.submitted >= stream.missAt && after < 64 && (stream.missMask >> after & 1);
  if (stream.lagging) {
    const auto sequence = stream.submitted - 1;
    stream.lagging->push(sequence, input);
    if (!stream.lagging->gpu) {
      const auto result = stream.lagging->results.find(sequence - a2::providerConfig.lead);
      missed = result == stream.lagging->results.end();
      if (!missed) std::ranges::copy(result->second, wet);
    }
  }
  if (!missed) return true;
  // A missed block leaves nothing playable. Any use of it is loud.
  std::fill_n(wet, GpuNam::blockSize, 1000.0f);
  return false;
}

std::uint64_t testShadowInputDrops(const NamCpuKernelState& state) noexcept {
  const auto& stream = *static_cast<const Stream*>(state.observer);
  if (stream.lagging) return stream.lagging->drops;
  return stream.dropAt && stream.submitted >= stream.dropAt;
}

bool testShadowPlayed(const NamCpuKernelState& state) noexcept {
  const auto& stream = *static_cast<const Stream*>(state.observer);
  if (stream.lagging) return !stream.lagging->gpu;
  return stream.shadowAt && stream.submitted == stream.shadowAt;
}

struct NamStageTestAccess {
  using Read = Processor::RigRead;
  static bool captureWorkerRunning(const Processor& p) { return p.captureExportThread_.joinable(); }
  static std::uint64_t activeWindowTicket(const Processor& p) {
    return p.callbackWindow_.activeTicket();
  }
  static std::uint64_t lastCaptureTicket(const Processor& p) {
    return p.callbackWindow_.publishingTicketForControl();
  }
  static bool captureIdentityPublished(const Processor& p) { return bool(p.activeCapture_); }
  static bool completedWindow(const Processor& p) { return p.callbackWindow_.finished(); }
  static bool captureSuspended(const Processor& p) {
    return p.captureExportSuspended_.load(std::memory_order_acquire);
  }
  static std::unique_ptr<Processor::A2Capture> takeAutomaticWithTicketForTest(
      Processor& p, std::uint64_t ticket) {
    return p.takeA2CaptureImpl(true, std::chrono::steady_clock::time_point::max(),
                               ticket, Processor::A2CaptureTake::Worker);
  }
  static bool attemptExpiredWorkerTakeForTest(Processor& p) {
    const auto ticket = p.captureExportOwnedTicket_.load(std::memory_order_acquire);
    // max() takes the rig lock without a timed try_lock. The injected clock
    // expires only at the post-acquire classification, so observation work
    // cannot make this synthetic probe fail before it reaches that guard.
    const auto now = std::chrono::steady_clock::now();
    captureTakeTestClock(p, now, now - std::chrono::milliseconds(1));
    const bool detached = bool(p.takeA2CaptureImpl(true, std::chrono::steady_clock::time_point::max(),
                                                  ticket, Processor::A2CaptureTake::Worker));
    captureTakeTestClock(p, {}, {});
    return detached;
  }
  static std::unique_ptr<Processor::A2Capture> takeAutomaticAtDeadlineForTest(
      Processor& p, std::uint64_t ticket) {
    return p.takeA2CaptureImpl(true, std::chrono::steady_clock::time_point::max(),
                               ticket, Processor::A2CaptureTake::Deadline);
  }
  static void writeCaptureForTest(Processor& p, std::unique_ptr<Processor::A2Capture> capture) {
    p.writeA2CaptureExport(std::move(capture));
  }
  static int serializerDeadlineVerdict(const Processor& p) {
    return p.testCaptureDeadlineVerdictSeen_.load(std::memory_order_acquire);
  }
  static void forceManualCaptureModeForTest(Processor& p) {
    p.captureExportMode_.store(1, std::memory_order_release);
  }
  static void captureExportFault(Processor& p, int phase) {
    p.testCaptureExportFault_.store(phase, std::memory_order_release);
  }
  static int pendingCaptureExportFault(const Processor& p) {
    return p.testCaptureExportFault_.load(std::memory_order_acquire);
  }
  static int captureExportCaught(const Processor& p) {
    return p.testCaptureExportCaught_.load(std::memory_order_acquire);
  }
  static int actualCaptureAllocationFailures(int phase) {
    return captureAllocationFailureCountForTest(phase);
  }
  static std::size_t actualCaptureAllocationSize(int phase) {
    return captureAllocationFailureSizeForTest(phase);
  }
  static void suspendCaptureWorker(Processor& p, bool suspend) {
    p.captureExportSuspended_.store(suspend, std::memory_order_release);
  }
  static bool captureArmed(const Processor& p) {
    return p.testCaptureWorkerArmed_.load(std::memory_order_acquire);
  }
  static bool captureWorkerAttempted(const Processor& p) {
    return p.testCaptureWorkerAttempted_.load(std::memory_order_acquire);
  }
  static bool captureWorkerReconciled(const Processor& p) {
    return p.testCaptureWorkerReconciled_.load(std::memory_order_acquire);
  }
  static void captureAfterQueuePause(Processor& p, bool pause) {
    p.testSetCapturePause(3, pause);
    p.testCaptureAfterQueuePause_.store(pause, std::memory_order_release);
  }
  static bool captureAfterQueueReached(const Processor& p) {
    return p.testCaptureAfterQueueReached_.load(std::memory_order_acquire);
  }
  static bool captureWorkerEnabled(const Processor& p) {
    return p.captureExportEnabled_.load(std::memory_order_acquire);
  }
  static std::uint64_t captureOwnedTicket(const Processor& p) {
    return p.captureExportOwnedTicket_.load(std::memory_order_acquire);
  }
  static void captureArmDeadlineMs(Processor& p, int ms) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    p.testCaptureArmDeadlineTicks_.store(until.time_since_epoch().count(), std::memory_order_release);
  }
  static void captureGraceMs(Processor& p, int ms) {
    p.testCaptureGraceMs_.store(ms, std::memory_order_release);
  }
  static std::chrono::steady_clock::time_point captureArmDeadline(const Processor& p) {
    return std::chrono::steady_clock::time_point{
        std::chrono::steady_clock::duration{
            p.testCaptureArmDeadlineTicks_.load(std::memory_order_acquire)}};
  }
  static void captureHealthyDelivery(Processor& p, bool enabled, std::uint64_t fallback = 0,
                                     std::uint64_t dropouts = 0, std::uint64_t protectedCpu = 0) {
    p.testCaptureFallbackBlocks_.store(fallback, std::memory_order_release);
    p.testCaptureDropouts_.store(dropouts, std::memory_order_release);
    p.testCaptureProtectedCpuBlocks_.store(protectedCpu, std::memory_order_release);
    p.testCaptureHealthyDelivery_.store(enabled, std::memory_order_release);
  }
  static void captureCounterSide(Processor& p, int side) {
    p.testCaptureCounterSide_.store(side, std::memory_order_release);
    p.testCaptureDeliveryCalls_.store(0, std::memory_order_release);
  }
  static void capturePostArmPause(Processor& p, bool pause) {
    p.testSetCapturePause(6, pause);
    p.testCapturePostArmPause_.store(pause, std::memory_order_release);
  }
  static bool capturePostArmReached(const Processor& p) {
    return p.testCapturePostArmReached_.load(std::memory_order_acquire);
  }
  static void captureBeforePublishPause(Processor& p, bool pause) {
    p.testSetCapturePause(5, pause);
    p.testCaptureBeforePublishPause_.store(pause, std::memory_order_release);
  }
  static bool captureBeforePublishReached(const Processor& p) {
    return p.testCaptureBeforePublishReached_.load(std::memory_order_acquire);
  }
  static bool captureBeforePublishRefused(const Processor& p) {
    return p.testCaptureBeforePublishRefused_.load(std::memory_order_acquire);
  }
  static bool captureWindowIdle(const Processor& p) { return p.callbackWindow_.idle(); }
  static std::unique_lock<std::mutex> holdCaptureRig(Processor& p) {
    return std::unique_lock<std::mutex>(p.rigMutex_);
  }
  static void pauseCaptureTakeRetry(Processor& p, bool pause) {
    p.testSetCapturePause(2, pause);
    p.testCaptureTakeRetryPause_.store(pause, std::memory_order_release);
  }
  static bool captureTakeRetryReached(const Processor& p) {
    return p.testCaptureTakeRetryReached_.load(std::memory_order_acquire);
  }
  static void captureTakeTestClock(Processor& p, std::chrono::steady_clock::time_point now,
                                   std::chrono::steady_clock::time_point deadline) {
    p.testCaptureTakeNowTicks_.store(now.time_since_epoch().count(), std::memory_order_release);
    p.testCaptureTakeDeadlineTicks_.store(deadline.time_since_epoch().count(), std::memory_order_release);
  }
  static bool captureTakeClockUsed(const Processor& p) {
    return p.testCaptureTakeClockUsed_.load(std::memory_order_acquire);
  }
  static void pauseCaptureWorkerLoop(Processor& p, int mode) {
    p.testSetCapturePause(1, mode != 0);
    p.testCaptureWorkerLoopPauseMode_.store(mode, std::memory_order_release);
  }
  static bool captureWorkerLoopReached(const Processor& p) {
    return p.testCaptureWorkerLoopReached_.load(std::memory_order_acquire);
  }
  static bool captureWorkerSawDeadline(const Processor& p, std::chrono::steady_clock::time_point deadline) {
    return p.testCaptureWorkerDeadlineSeenTicks_.load(std::memory_order_acquire) ==
        deadline.time_since_epoch().count();
  }
  static int capturePostAcquireDeadlineCount(const Processor& p) {
    return p.testCapturePostAcquireDeadlineCount_.load(std::memory_order_acquire);
  }
  static int capturePostAcquireDetachCount(const Processor& p) {
    return p.testCapturePostAcquireDetachCount_.load(std::memory_order_acquire);
  }
  static int captureGraceTakeCount(const Processor& p) {
    return p.testCaptureGraceTakeCount_.load(std::memory_order_acquire);
  }
  static int captureGraceSawWritingCount(const Processor& p) {
    return p.testCaptureGraceSawWritingCount_.load(std::memory_order_acquire);
  }
  static int captureGraceSuccessfulTakeCount(const Processor& p) {
    return p.testCaptureGraceSuccessfulTakeCount_.load(std::memory_order_acquire);
  }
  static bool captureBarrierExpired(const Processor& p) {
    return p.testCapturePauseExpired();
  }
  static int captureBarrierExpiredClass(const Processor& p) {
    return p.testCapturePauseExpiredClass();
  }
  static void capturePauseBudget(Processor& p, int iterations) {
    p.testCapturePauseBudget_.store(iterations, std::memory_order_release);
  }
  static void setPauseDecisionForTest(Processor& p, int kind, bool pause) {
    p.testSetCapturePause(kind, pause);
  }
  static bool pauseDecisionForTest(Processor& p, int kind, std::atomic<bool>& reached,
                                   std::atomic<bool>& entered, std::atomic<bool>& continueDecision) {
    return p.testA2CapturePause([&] {
      entered.store(true, std::memory_order_release);
      while (!continueDecision.load(std::memory_order_acquire)) std::this_thread::yield();
      return true;
    }, reached, kind);
  }
  static bool expirePauseForTest(Processor& p, int kind) {
    p.testSetCapturePause(kind, true);
    p.testCapturePauseBudget_.store(0, std::memory_order_release);
    std::atomic<bool> reached{false};
    return !p.testA2CapturePause([] { return true; }, reached, kind) &&
        reached.load(std::memory_order_acquire);
  }
  static void captureBarrierObserver(Processor& p, std::atomic<bool>& observer) {
    p.testCaptureBarrierExpiredObserver_.store(&observer, std::memory_order_release);
  }
  static std::uint64_t captureContendedTakeSequence(const Processor& p) {
    return p.testCaptureContendedTakeSequence_.load(std::memory_order_acquire);
  }
  static std::uint64_t captureClassifiedTakeSequence(const Processor& p) {
    return p.testCaptureClassifiedTakeSequence_.load(std::memory_order_acquire);
  }
  static std::uint64_t captureExpiredTakeSequence(const Processor& p) {
    return p.testCaptureExpiredTakeSequence_.load(std::memory_order_acquire);
  }
  static std::uint64_t captureTakeSequence(const Processor& p) {
    return p.testCaptureTakeSequence_.load(std::memory_order_acquire);
  }
  static int captureArmTryLockFailures(const Processor& p) {
    return p.testCaptureArmTryLockFailures_.load(std::memory_order_acquire);
  }
  static int captureArmStartedBeforeDeadline(const Processor& p) {
    return p.testCaptureArmStartedBeforeDeadline_.load(std::memory_order_acquire);
  }
  static int captureTakeTryLockFailures(const Processor& p) {
    return p.testCaptureTakeTryLockFailures_.load(std::memory_order_acquire);
  }
  static void captureWriterPause(Processor& p, bool pause) {
    p.testSetCapturePause(7, pause);
    p.testCaptureWriterPause_.store(pause, std::memory_order_release);
  }
  static bool captureWriterReached(const Processor& p) {
    return p.testCaptureWriterReached_.load(std::memory_order_acquire);
  }
  static void clearCaptureReadyForTest(Processor& p) {
    p.captureExportReadyGeneration_.store(0, std::memory_order_release);
  }
  static std::uint64_t captureReadyGeneration(const Processor& p) {
    return p.captureExportReadyGeneration_.load(std::memory_order_acquire);
  }
  static void pauseCaptureArm(Processor& p, bool pause) {
    p.testSetCapturePause(4, pause);
    p.testCaptureArmPause_.store(pause, std::memory_order_release);
  }
  static bool captureArmReached(const Processor& p) {
    return p.testCaptureArmReached_.load(std::memory_order_acquire);
  }
  static void observeCaptureDeliveryForTest(Processor& p, t3k::a2::CallbackWindow::Delivery delivery) {
    std::lock_guard lock(p.rigMutex_);
    if (!p.rig_->captureGeneration) p.rig_->captureGeneration = ++p.captureGeneration_;
    p.observeCaptureExportDelivery(*p.rig_, delivery,
        p.captureExportArmedGeneration_.load(std::memory_order_acquire));
  }
  static void cancelCapture(Processor& p) {
    std::lock_guard lock(p.rigMutex_);
    p.cancelA2Capture();
  }
  static std::unique_ptr<Processor> fixedProcessor() {
    auto p = std::make_unique<Processor>(std::string{});
    p->observeHost_ = false;
    return p;
  }
  static bool isolated(const Processor& p) { return p.preferencesPath_.empty(); }
  static void checkMeterPeaks() {
    auto p = fixedProcessor();
    const auto write = [&](float x) {
      p->accumulatePeak(p->inputMeterPeak_, x);
      p->accumulatePeak(p->outputMeterPeaks_[0], x / 2);
      p->accumulatePeak(p->outputMeterPeaks_[1], x / 4);
      p->publishBlockPeaks(0, {x / 8, x / 16});
    };
    const auto read = [&] {
      const auto main = p->takeMeterPeaks();
      const auto block = p->takeBlockMeterPeaks(0);
      return std::array{main.input, main.left, main.right, block.input, block.output};
    };
    constexpr std::array peaks{1.f, .5f, .25f, .125f, .0625f};
    write(.75f);
    write(1.f);
    write(.25f);
    check(read() == peaks && read() == std::array<float, 5>{}, "Meter max or consume changed");
    std::atomic<bool> ready{false}, done{false};
    std::array<float, 5> high{};
    std::thread reader([&] {
      const auto consume = [&] {
        const auto values = read();
        for (size_t i = 0; i < high.size(); ++i) high[i] = std::max(high[i], values[i]);
      };
      ready.store(true, std::memory_order_release);
      while (!done.load(std::memory_order_acquire)) consume();
      consume();
    });
    while (!ready.load(std::memory_order_acquire)) std::this_thread::yield();
    for (int i = 0; i < 32768; ++i) write(i == 16384 ? 1.f : .25f);
    done.store(true, std::memory_order_release);
    reader.join();
    check(high == peaks && read() == std::array<float, 5>{}, "Concurrent meter read lost a peak");
  }
  static void checkObservedPublication() {
    Processor::Rig before, after;
    Processor::PublishedRig published(&before);
    a2::ObservedBlock observed;
    for (int i = 0; i < 4; ++i) published.observe(observed, 64, true);
    const auto first = observed.current();
    // Preempt process() after changing the observation, before RigRead.
    // There may be no later audio-side access until the CAS has finished.
    const bool stale = published.promote(&after, [&] {
      const bool checked = observed.current() == first;
      published.observe(observed, 64, false);
      return checked;
    });
    check(!stale && published.load() == &before,
          "A reset before RigRead allowed stale installation");
    for (int i = 0; i < 4; ++i) published.observe(observed, 64, true);
    // Now let control claim *after* cancellation but before the old
    // observation has been reset. The old token still appears current.
    const auto inFlight = observed.current();
    published.invalidate([&] {
      check(inFlight && !published.promote(&after, [&] { return observed.current() == inFlight; }),
            "An in-progress invalidation admitted a new claim");
      observed.reset();
    });
    for (int i = 0; i < 4; ++i) published.observe(observed, 64, true);
    const auto second = observed.current();
    bool keptOld = false;
    const bool exchanged = published.promote(&after, [&] {
      const bool checked = observed.current() == second;
      // Force an audio reset after the final successful token read.
      // It must cancel the actual pointer exchange, even on same-size return.
      published.observe(observed, 64, false);
      keptOld = published.load() == &before;
      for (int i = 0; i < 4; ++i) published.observe(observed, 64, true);
      return checked;
    });
    check(first && first != second && keptOld && !exchanged && published.load() == &before &&
          observed.current() && observed.current() != second,
          "A reset between token check and installation published a stale rig");
    check(!published.promote(&after, [&] { return observed.current() == first; }) &&
          published.load() == &before, "A superseded token changed the rig");
    check(published.promote(&after, [&] { return published.observe(observed, 64, true) == observed.current() && published.load() == &before; }) &&
          published.load() == &after, "A matching callback cancelled a valid promotion");
    for (int i = 0; i < 32; ++i) {
      published.store(&before);
      check(!published.promote(&after, [&] {
              (void)published.load();
              return true;
            }, true) && published.load() == &before,
            "Quiet promotion published after a concurrent load");
    }
  }
  // A control edit can publish a rig prepared for an earlier observation of
  // the very same size. Advance just the audio-side observation, not the rig.
  static void replaceObservation(Processor& p, int frames) {
    const auto prior = p.observedBlock_.current();
    p.published_.observe(p.observedBlock_, frames, false);
    for (int i = 0; i < 4; ++i) p.published_.observe(p.observedBlock_, frames, true);
    check(prior && p.observedBlock_.current() && prior != p.observedBlock_.current(),
          "Failed to create a stale callback token");
  }
  static auto observation(const Processor& p) { return p.observedBlock_.current(); }
  static const auto& cells(const Processor& p, size_t i) {
    return p.rig_->blocks.at(i).a2Cells;
  }
  static std::string_view retryFailure(const Processor& p, size_t i) {
    return p.rig_->blocks.at(i).a2RetryFailure;
  }
  static void pace(Processor& p, int frames) {
    // Round up so every simulated 48 kHz callback meets its nominal gap.
    p.testA2CallbackClock_.fetch_add((1'000'000'000ULL * frames + 47999) / 48000,
                                    std::memory_order_relaxed);
  }
  // The next simulated callback comes this many frames too soon.
  static void hasten(Processor& p, int frames) {
    p.testA2CallbackClock_.fetch_sub(1'000'000'000ULL * frames / 48000, std::memory_order_relaxed);
  }
  static bool observing(Processor& p) {
    std::lock_guard lock(p.observationMutex_);
    return p.observationPending_;
  }
  static bool simulateIdle(Processor& p, bool atLimit) {
    return simulateGap(p, atLimit ? Processor::a2IdleLimit
                                  : Processor::a2IdleLimit - std::chrono::nanoseconds(1));
  }
  static void missDeadline(NamStage& stage) {
    setProviderActive(stage, false);
    stage.gpu_->testDeadlineMissed_.store(true);
  }
  // The block in flight turns out late while its retired worker is joined.
  static void missDeadlineAtStop(NamStage& stage) {
    stream(stage).lateAtStop = &stage.gpu_->testDeadlineMissed_;
  }
  static void stopObservation(Processor& p) { p.stopA2Observation(); }
  static unsigned lateStops(Processor& p) {
    std::lock_guard lock(p.rigMutex_);
    return p.a2LateStops_;
  }
  static bool simulateGap(Processor& p, std::chrono::nanoseconds elapsed) {
    const auto now = std::chrono::steady_clock::now();
    p.serviceA2ControlAt(now);
    std::unique_lock lock(p.rigMutex_);
    const auto since = p.a2IdleSince_;
    lock.unlock();
    return p.serviceA2ControlAt(since + elapsed);
  }
  static auto holdControl(Processor& p) { return std::unique_lock(p.rigMutex_); }
  static void awaitIdle(Processor& p) {
    // No editor tick. This deadline only bounds a stalled worker. The
    // callback schedule itself never depends on wall time.
    std::unique_lock lock(p.observationMutex_);
    check(p.observationWake_.wait_for(lock, std::chrono::seconds(10),
          [&] { return !p.observationPending_; }), "Observation worker did not finish");
  }
  static const NAM_SAMPLE* output(const NamStage& stage) { return stage.output_.data(); }
  // The old transport borrows the old DSP until its worker has joined.
  // Observe identity, without dereferencing a potentially retired object.
  static void checkMoveOrder(const Bytes& bytes) {
    struct Order final : NamShadowObserver {
      bool beforeProcess() noexcept override { return true; }
      void afterProcess() noexcept override {}
      void startingTeardown() noexcept override {}
      void finishedTeardown() noexcept override {
        matched = owner && owner->get() == expected;
        ++finished;
      }
      const std::unique_ptr<nam::DSP>* owner = nullptr;
      const nam::DSP* expected = nullptr;
      unsigned finished = 0;
      bool matched = false;
    } order;
    NamStage destination, replacement;
    destination.load(bytes);
    replacement.load(bytes);
    order.owner = &destination.model_;
    order.expected = destination.model_.get();
    destination.gpu_ = GpuNam::delayedCpu(bytes, a2::providerConfig.lead, 0, &order);
    check(bool(destination.gpu_), "Failed to create a retirement probe");
    const auto* incoming = replacement.model_.get();
    destination = std::move(replacement);
    check(order.finished == 1 && order.matched && destination.model_.get() == incoming,
          "Move assignment released the borrowed model before stopping its transport");
  }

  static std::unique_ptr<GpuNam> standIn(std::span<const uint8_t> bytes, uint32_t lead,
                                         size_t child, nam::DSP& cpu, float modelSize) {
    const auto free = std::ranges::find(slots.streams, false, &Stream::taken);
    check(free != slots.streams.end(), "No free simulated transport");
    free->taken = true;
    free->submitted = free->missAt = free->dropAt = free->shadowAt = 0;
    free->shadowOnly = free->offlineShadow = free->workerStops = 0;
    free->timedShadow = false;
    free->missMask = 1;
    free->revokeAfterSubmit = nullptr;
    free->lateAtStop = nullptr;
    free->lagging.reset();
    free->queue = {};
    auto node = GpuNam::delayedCpu(bytes, lead, child, &*free);
    if (node && (slots.simulateAll || std::exchange(slots.simulateNext, false))) {
      cpu.ResetAndPrewarm(48000, GpuNam::blockSize);
      node->state_ = GpuNam::makeCpuState(cpu, &*free);
      node->reserveOnly_ = false;
      node->a2_ = node->a2Activated_ = true;
      const auto selected = importA2Model(bytes, modelSize);
      check(selected && selected->index == child, "Simulated tier identity changed");
      node->a2CaptureModelId_ = a2TierId(*selected);
      node->a2CaptureArtifactSha_ = pulp::runtime::sha256_hex(bytes.data(), bytes.size());
    }
    return node;
  }
  static bool liveEngine(NamStage& stage) {
    return stage.gpu_->path_ == GpuNam::Path::Live;
  }
  static void revokeDelivery(NamStage& stage) {
    stage.gpu_->revokeA2DeliveryForTest();
  }
  static void setProviderActive(NamStage& stage, bool active) {
    stage.gpu_->testProviderActive_.store(active, std::memory_order_relaxed);
  }
  static void setParkPublishHook(Processor& p, void (*hook)(void*), void* context) {
    auto lock = holdControl(p);
    p.testBeforeParkPublish_ = hook;
    p.testParkContext_ = context;
  }
  static bool protectedDelivery(const NamStage& stage) {
    return stage.gpu_->a2Protected_.load(std::memory_order_relaxed);
  }
  static Stream& stream(NamStage& stage) {
    return *static_cast<Stream*>(stage.gpu_->observerForTest());
  }
  static constexpr int historyBlocks = GpuNam::historyBlocks;
  static unsigned submitted(NamStage& stage) { return stream(stage).submitted; }
  // A stopped stage can feed the CPU shadow until its reserve has full
  // history. Those untimed quanta must never be offered to the GPU.
  static bool shadowContinuedWithoutGpu(NamStage& stage, unsigned prior) {
    const auto& s = stream(stage);
    return protectedDelivery(stage) && !stage.a2ProviderActive() && !s.timedShadow &&
           s.shadowOnly > 0 && s.submitted == prior + s.shadowOnly;
  }
  static void loseBetweenQuanta(NamStage& stage, GpuRigProtection& protection) {
    std::array<NAM_SAMPLE, 2 * GpuNam::blockSize> input{}, output{};
    auto& streamState = stream(stage);
    streamState.revokeAfterSubmit = &stage.gpu_->testProviderActive_;
    stage.gpu_->processBlock(input.data(), output.data(), input.size(), protection);
    check(!streamState.revokeAfterSubmit && submitted(stage) == 1 && protectedDelivery(stage),
          "Second quantum submitted after provider loss in the same adapter call");
  }
  // A failure loses that slice, or leaves it half done in the inner state.
  enum class Fault { throws, throwsLate, nan };
  struct FailingReserve final : nam::DSP {
    explicit FailingReserve(std::unique_ptr<nam::DSP> dsp) : nam::DSP(1, 1, 48000), inner(std::move(dsp)) {}
    void process(NAM_SAMPLE** in, NAM_SAMPLE** out, int count) override {
      if (fault == Fault::nan && poisoned) {
        std::fill_n(out[0], count, std::numeric_limits<NAM_SAMPLE>::quiet_NaN());
        return;
      }
      if (std::exchange(fail, false)) {
        poisoned = true;
        if (fault == Fault::throwsLate) {
          std::fill_n(in[0], count, NAM_SAMPLE{100});
          inner->process(in, out, count);
        }
        if (fault != Fault::nan) throw std::runtime_error("reserve fixture");
      }
      inner->process(in, out, count);
    }
    std::unique_ptr<nam::DSP> inner;
    bool fail = false, poisoned = false;
    Fault fault = Fault::throws;
  };
  static FailingReserve& failingReserve(NamStage& stage) {
    auto& reserve = stage.gpu_->delay_->reserve;
    reserve = std::make_unique<FailingReserve>(std::move(reserve));
    return static_cast<FailingReserve&>(*reserve);
  }
  static NamStage& stage(Processor& p, size_t i) {
    return std::get<Processor::ModelAsset>(p.rig_->blocks.at(i).asset)->stage;
  }
  static GpuRigProtection& protection(Processor& p) { return p.gpuProtection_; }
  static const NAM_SAMPLE* untimed(NamStage& stage, size_t frames, GpuRigProtection& guard) {
    // The partial-quantum adapter tests have no outer host callbacks.
    check(frames <= stage.chunkSize(), "Untimed render exceeds the prepared buffer");
    stage.gpu_->processBlock(stage.input(), stage.output_.data(), frames, guard);
    return stage.output_.data();
  }
  static void render(Processor& p, std::span<float> samples, uint64_t stamp) {
    Read read(p);
    check(!read.rig->compact && !read.rig->route, "Expected a serial rig");
    for (const auto& block : read.rig->blocks)
      std::get<Processor::ModelAsset>(block.asset)->stage.beginA2Callback(stamp, samples.size(), true);
    p.renderSerial(*read.rig, samples, {}, -18.5f, false);
  }
  static bool cachedModelMatches(Processor& p) {
    return &p.rig_->nam->stage == &stage(p, p.blockCount() - 1);
  }
};

std::unique_ptr<GpuNam> a2::Host::prepare(double rate, int frames, float modelSize, nam::DSP& cpu,
                                          std::span<const uint8_t> bytes, A2RuntimeConfig config,
                                          NamShadowObserver*) {
  const auto prepared = prepareCallbackTiming(rate, frames, cpu.GetExpectedSampleRate());
  schedule_ = CallbackSchedule(prepared);
  check(status_.tier && prepared && config.valid(), "Invalid fixture preparation");
  if (slots.refuse128 && frames == 128) return refuse("deadline_too_tight");
  if (bytes.empty()) {
    if (auto hook = std::exchange(slots.duringMeasure, {})) hook();
    if (slots.noRecord) return refuse("no_record");
    status_.eligible = true;
    return {};
  }
  ++slots.attempts;
  if (slots.noRecord) return refuse("no_record");
  if (slots.live == A2GpuLease::capacity) {
    ++slots.full;
    return refuse("stream_capacity");
  }
  check(++slots.live <= A2GpuLease::capacity, "Fifth start");
  ++slots.starts;
  auto node = NamStageTestAccess::standIn(bytes, config.lead, status_.tier->index, cpu, modelSize);
  check(bool(node), "Could not construct CPU stand-in");
  if (auto hook = std::exchange(slots.duringStart, {})) hook();
  if (slots.failStart) {
    if (slots.beforeFailedStart) slots.beforeFailedStart();
    return refuse("provider_unavailable");
  }
  status_.providerActive = status_.eligible = true;
  return node;
}
} // namespace t3k

namespace {
using Access = t3k::NamStageTestAccess;

// A failed acknowledgement must never strand a paused worker or a joinable
// callback thread while the test unwinds.
struct CaptureControlScope {
  Processor& processor;
  std::thread writer;
  std::exception_ptr writerError;
  bool preserveSuspensionForShutdown = false;
  bool expectBarrierExpiry = false;

  explicit CaptureControlScope(Processor& p) : processor(p) {}
  CaptureControlScope(const CaptureControlScope&) = delete;
  CaptureControlScope& operator=(const CaptureControlScope&) = delete;
  ~CaptureControlScope() noexcept(false) {
    release();
    if (writer.joinable()) writer.join();
    if (!expectBarrierExpiry && std::uncaught_exceptions() == 0)
      check(!Access::captureBarrierExpired(processor),
            "capture control completed after its test barrier expired");
  }
  void release() noexcept {
    Access::pauseCaptureWorkerLoop(processor, 0);
    Access::pauseCaptureTakeRetry(processor, false);
    Access::captureAfterQueuePause(processor, false);
    Access::capturePostArmPause(processor, false);
    Access::captureBeforePublishPause(processor, false);
    Access::captureWriterPause(processor, false);
    Access::pauseCaptureArm(processor, false);
    if (!preserveSuspensionForShutdown) Access::suspendCaptureWorker(processor, false);
  }
  template <class Fn>
  void startWriter(Fn&& fn) {
    writer = std::thread([this, task = std::forward<Fn>(fn)]() mutable {
      try { task(); } catch (...) { writerError = std::current_exception(); }
    });
  }
  void joinWriter() {
    Access::captureWriterPause(processor, false);
    if (writer.joinable()) writer.join();
    if (writerError) std::rethrow_exception(writerError);
  }
};
void checkWriterThreadExceptionRelay() {
  auto processor = Access::fixedProcessor();
  CaptureControlScope scope{*processor};
  scope.startWriter([] { throw std::runtime_error("v7 writer exception probe"); });
  bool reported = false;
  try { scope.joinWriter(); }
  catch (const std::runtime_error& error) {
    reported = std::string_view(error.what()) == "v7 writer exception probe";
  }
  check(reported, "callback writer exception was not reported after join");
}
using Host = pulp::format::HeadlessHost;
std::unique_ptr<pulp::format::Processor> makeProcessor() {
  return Access::fixedProcessor();
}

std::unique_ptr<pulp::format::Processor> makeObservedProcessor() {
  return std::make_unique<Processor>(std::string{});
}

Processor& four(Host& host, const Bytes& bytes) {
  check(!slots.live, "Leaked slot from previous case");
  auto& p = static_cast<Processor&>(*host.processor());
  for (int i = 0; i < 4; ++i) p.loadCatalogAsset(bytes, true, true);
  p.setGpuRequested(true);
  check(p.deserialize_plugin_state(p.serialize_plugin_state()), "Could not reset history");
  host.prepare(48000, 64, 2, 2);
  check(slots.live == 4 && p.latency_samples() == 4 * delay, "Missing initial slots");
  return p;
}

// These are independent processors, each with one model. Report the transport
// plus adapter delay once per processor, with one conversion at the host edge.
void checkParallelPdc(const Bytes& bytes) {
  struct Row { int rate, conversion, added; };
  constexpr Row rows[] = {{44100, 29, 706}, {48000, 0, 768}, {96000, 76, 1536}};
  static_assert(t3k::a2::providerConfig.lead == 5 && delay == 768);
  for (const auto [rate, conversion, added] : rows) {
    for (int block : {32, 64, 128}) {
      for (bool high : {false, true}) {
        for (int count : {1, 4}) {
          check(!slots.live, "PDC test leaked an A2 slot");
          std::array<std::unique_ptr<Host>, 4> hosts;
          for (int i = 0; i < count; ++i) {
            hosts[i] = std::make_unique<Host>(makeProcessor);
            auto& host = *hosts[i];
            auto& p = static_cast<Processor&>(*host.processor());
            p.loadCatalogAsset(bytes, true, false);
            if (p.blockTierOptions(0).value().high() != high)
              check(p.setBlockTier(p.catalogReplaceTarget(0).value(), p.restoreGeneration(), high),
                    "Could not select the PDC fixture tier");
            p.setGpuRequested(true);
            host.prepare(rate, block, 2, 2);
          }
          check(slots.live == count, "Expected one independent A2 slot per processor");
          for (int i = 0; i < count; ++i) {
            auto& p = static_cast<Processor&>(*hosts[i]->processor());
            const auto& stage = Access::stage(p, 0);
            check(stage.a2Prepared() && stage.a2Status().tier &&
                  stage.a2Status().tier->index == static_cast<unsigned>(high) &&
                  stage.latencySamples() == delay, "Incorrect A2 stage delay or tier");
            check(p.gpuStatus().latencySamples == added && p.latency_samples() == conversion + added,
                  "A2 GPU status or host compensation disagrees with the active lead");
            p.setGpuRequested(false);
            check(p.gpuStatus().latencySamples == 0 && p.latency_samples() == conversion,
                  "Switching to CPU retained A2 compensation");
          }
          std::cout << "a2_pdc rate=" << rate << " block=" << block << " instances=" << count
                    << " tier=" << (high ? "Full" : "Lite") << " added=" << added
                    << " host=" << conversion + added << " cpu=" << conversion << '\n';
        }
      }
    }
  }
}

void tier(Processor& p, bool high) {
  check(p.setBlockTier(p.catalogReplaceTarget(3).value(), p.restoreGeneration(), high),
        "Tier edit rejected");
  check(p.blockTierOptions(3)->high() == high, "Wrong tier after edit");
}

void enable(Processor& p, bool state) {
  auto settings = p.blockSettings(3).value();
  settings.enabled = state;
  check(p.setBlockSettings(3, settings), "Bypass change rejected");
}

void roundTrip(Processor& p, const Bytes& before) {
  const auto after = p.serialize_plugin_state();
  const auto generation = p.restoreGeneration();
  check(before != after && p.undoChain() && p.serialize_plugin_state() == before,
        "One undo did not restore the exact previous state");
  check(p.redoChain() && p.serialize_plugin_state() == after &&
        p.restoreGeneration() == generation + 2 && !p.redoChain(), "Redo or generation mismatch");
}

void checkEdits(const Bytes& bytes, const std::filesystem::path& preset) {
  Host host(makeProcessor);
  auto& p = four(host, bytes);
  const auto baseline = p.serialize_plugin_state();
  const auto start = slots.starts, full = slots.full;
  const auto generation = p.restoreGeneration();
  std::array<std::weak_ptr<const void>, 3> peers;
  for (size_t i = 0; i < peers.size(); ++i) peers[i] = p.catalogReplaceTarget(i)->identity;
  const auto old = p.catalogReplaceTarget(3).value();
  const auto held = old.identity.lock();
  tier(p, true);
  check(held && !p.setBlockTier(old, generation, false), "Stale UI identity was accepted");
  check(slots.starts == start + 1 && slots.full == full + 1 && slots.live == 4 &&
        p.latency_samples() == 4 * delay && p.restoreGeneration() == generation &&
        Access::cachedModelMatches(p), "Tier handoff lost capacity, cache or latency");
  roundTrip(p, baseline);
  check(p.undoChain() && !p.undoChain() && p.redoChain(), "Extra undo entry for promotion");
  check(slots.starts == start + 5 && slots.live == 4, "Undo or redo restarted unrelated stages");

  check(!std::filesystem::exists(preset), "Supply a new path for the preset fixture");
  p.savePreset(preset);
  const auto saved = p.serialize_plugin_state();
  p.loadCatalogAsset(t3k::fixtures::a2SignalBytes(0.5f), true, false, p.catalogReplaceTarget(3));
  roundTrip(p, saved);
  check(p.blockTierOptions(3)->high() && slots.live == 4, "Replacement lost Full or capacity");
  const auto replaced = p.serialize_plugin_state();
  const auto beforePreset = p.restoreGeneration();
  p.loadPreset(preset);
  std::filesystem::remove(preset);
  check(p.serialize_plugin_state() == saved && p.restoreGeneration() == beforePreset + 1 &&
        slots.live == 4 && p.latency_samples() == 4 * delay, "Preset handoff failed");
  roundTrip(p, replaced);
  for (size_t i = 0; i < peers.size(); ++i)
    check(peers[i].lock() == p.catalogReplaceTarget(i)->identity.lock(), "Sibling history replaced");

  enable(p, false);
  const auto disabledStarts = slots.starts;
  tier(p, false);
  check(slots.live == 3 && slots.starts == disabledStarts && p.latency_samples() == 3 * delay,
        "Bypassed model retained or started a slot");
  const auto disabled = p.serialize_plugin_state();
  enable(p, true);
  roundTrip(p, disabled);
  check(slots.live == 4 && p.latency_samples() == 4 * delay &&
        Access::stage(p, 3).a2Status().tier->index == 0, "Re-enable lost the bypassed tier");

  const auto state = p.serialize_plugin_state();
  auto broken = state;
  broken.pop_back();
  const auto history = p.historyAvailability();
  check(!p.deserialize_plugin_state(broken) && p.serialize_plugin_state() == state &&
        p.historyAvailability() == history && slots.live == 4, "Bad restore mutated rig/history");
  const auto beforeRestore = slots.starts;
  check(p.deserialize_plugin_state(state) && slots.starts == beforeRestore + 4 &&
        slots.live == 4 && !p.undoChain() && p.latency_samples() == 4 * delay,
        "Complete restore did not reclaim all four slots");
  auto first = p.blockSettings(0).value();
  first.enabled = false;
  check(p.setBlockSettings(0, first) && slots.live == 3, "First bypass did not free a slot");
  check(p.deserialize_plugin_state(state) && slots.live == 4 && p.latency_samples() == 4 * delay &&
        Access::stage(p, 3).a2Prepared(), "Restoring first bypass lost the last active slot");
  const auto beforeAppend = slots.starts;
  p.loadCatalogAsset(bytes, true, true);
  check(slots.starts == beforeAppend && slots.live == 4 &&
        !Access::stage(p, 4).latencySamples() && p.latency_samples() == 4 * delay,
        "A true fifth stream inherited a replacement slot");
}

void checkPresetHistory(const Bytes& bytes, const std::filesystem::path& preset) {
  Host host(makeProcessor), author(makeProcessor);
  auto& p = four(host, bytes);
  p.loadCatalogAsset(bytes, true, true);
  const auto enabled = p.serialize_plugin_state();
  // Author the preset without preparing another instance or taking leases.
  auto& source = static_cast<Processor&>(*author.processor());
  check(source.deserialize_plugin_state(enabled), "Could not copy five-model rig");
  auto first = source.blockSettings(0).value();
  first.enabled = false;
  check(source.setBlockSettings(0, first), "Could not author first bypass");
  const auto bypassed = source.serialize_plugin_state();
  check(!std::filesystem::exists(preset), "Supply a new path for the preset fixture");
  source.savePreset(preset);
  const auto verify = [&](bool bypass, const char* detail) {
    if (p.latency_samples() != 4 * delay)
      throw std::runtime_error(std::string(detail) + " (PDC " + std::to_string(p.latency_samples()) +
                               ", expected " + std::to_string(4 * delay) + ")");
    check(slots.live == 4 && p.serialize_plugin_state() == (bypass ? bypassed : enabled), detail);
    for (size_t i = 0; i < 5; ++i) {
      const bool admitted = i != (bypass ? 0u : 4u);
      const auto& stage = Access::stage(p, i);
      check(p.blockSettings(i)->enabled == (i != 0 || !bypass) &&
            stage.a2Prepared() == admitted && stage.latencySamples() == (admitted ? delay : 0), detail);
    }
  };
  verify(false, "Fifth enabled model must start undelayed");
  const auto starts = slots.starts;
  p.loadPreset(preset);
  std::filesystem::remove(preset);
  verify(true, "Preset did not transfer the first lease to the fifth model");
  check(p.undoChain(), "Preset undo refused");
  verify(false, "Preset undo added a fifth delay or lost an original lease");
  check(p.redoChain(), "Preset redo refused");
  verify(true, "Preset redo lost the bypass or the fifth lease");
  check(slots.starts == starts + 3, "Preset history restarted unchanged siblings");

  // Put the undelayed model first, then free a slot. During undo the
  // earlier CPU model must leave that slot for the last saved owner.
  check(p.undoChain() && p.moveBlock(4, 0), "Could not move the CPU model first");
  auto last = source.blockSettings(4).value();
  last.enabled = false;
  check(source.setBlockSettings(4, last) && !std::filesystem::exists(preset), "Could not author two bypasses");
  source.savePreset(preset);
  p.loadPreset(preset);
  std::filesystem::remove(preset);
  check(slots.live == 3 && p.latency_samples() == 3 * delay, "Two bypasses failed to release a lease");
  check(p.undoChain() && slots.live == 4 && p.latency_samples() == 4 * delay &&
        !Access::stage(p, 0).latencySamples() && Access::stage(p, 4).a2Prepared(),
        "A saved CPU model took the last owner's free lease");
}

void checkRevokedDeliveryRestore(const Bytes& bytes, const std::filesystem::path& preset) {
  Host host(makeProcessor);
  auto& p = four(host, bytes);
  check(!std::filesystem::exists(preset), "Supply a new path for the revocation fixture");
  p.savePreset(preset);
  const auto attempts = slots.attempts;
  const auto starts = slots.starts;
  auto& playing = Access::stage(p, 3);
  Access::revokeDelivery(playing);
  playing.beginA2Callback(1234, 64, false);
  check(playing.a2Prepared() && !playing.a2ProviderActive() && !playing.a2ReserveOnly() &&
        playing.a2Status().reason == "delivery_stopped" &&
        Access::protection(p).dropouts.load() == 0,
        "The fixture did not model a revoked delivery with admission retained");

  p.loadPreset(preset);
  std::filesystem::remove(preset);
  auto& restored = Access::stage(p, 3);
  check(slots.attempts == attempts + 2 && slots.starts == starts + 1 && slots.live == 4 &&
        restored.a2Prepared() && restored.a2ProviderActive() &&
        p.gpuStatus().dropoutBlocks == 0 && Access::protection(p).dropouts.load() == 0,
        "Identical preset reused revoked A2 delivery or failed to re-admit it");
}

void checkProviderLoss(const Bytes& bytes, bool live) {
  Host host(makeProcessor);
  auto& p = static_cast<Processor&>(*host.processor());
  p.loadCatalogAsset(bytes, true, false);
  p.setGpuRequested(true);
  slots.simulateNext = true;
  constexpr int q = t3k::GpuNam::blockSize, frames = q / 2;
  host.prepare(48000, frames, 2, 2);
  auto& stage = Access::stage(p, 0);
  auto& protection = Access::protection(p);
  const auto starts = slots.starts;
  const auto root = t3k::fixtures::Json::parse(bytes);
  auto reference = nam::get_dsp(root.at("config").at("submodels").at(0).at("model"));
  reference->ResetAndPrewarm(48000, q);
  const auto signal = [](int i) { return 0.125f * std::sin(0.051f * (i + 1)); };
  // Lose the provider halfway through a quantum. Only the already-staged
  // tail may play. The local stop must survive a later healthy snapshot.
  const int loss = (live ? delay : 0) + q + frames;
  const int boundary = loss + frames;
  const int reserve = std::max(delay, boundary);
  bool heard = false;
  // A stopped provider does not stop the shadow. It plays until the reserve
  // has the full input history, so no sample may differ from the CPU model.
  const int warm = live ? Access::historyBlocks : 0;
  for (int pos = 0; pos < reserve + (warm + 3) * q; pos += frames) {
    if (pos == loss) {
      check(stage.a2Prepared() && stage.a2ProviderActive() && Access::liveEngine(stage) == live &&
            Access::submitted(stage) == static_cast<unsigned>(pos / q), "Healthy priming or live transport stopped early");
      Access::setProviderActive(stage, false);
      if (live) {
        const auto status = p.gpuStatus();
        check(status.a2Refusal == "delivery_stopped" && status.fallbackStages == 1,
              "Control status missed provider loss");
      }
    }
    stage.beginA2Callback(900'000'000ULL + 2'000'000ULL * (pos / frames), frames, true);
    if (pos == loss)
      check(!Access::protectedDelivery(stage) && !protection.dropouts.load(),
            "Provider loss fixture pre-tripped schedule or protection");
    std::array<NAM_SAMPLE, frames> due{}, expected{};
    for (int i = 0; i < frames; ++i) {
      stage.input()[i] = signal(pos + i);
      if (pos >= delay) due[i] = signal(pos + i - delay);
    }
    if (pos >= delay) {
      NAM_SAMPLE* in[]{due.data()};
      NAM_SAMPLE* out[]{expected.data()};
      reference->process(in, out, frames);
    }
    const auto* wet = stage.process(frames, protection, frames);
    if (pos >= loss) {
      if (pos == loss) Access::setProviderActive(stage, true);
      check(Access::protectedDelivery(stage) && !stage.a2ProviderActive() && stage.a2Prepared() &&
            !stage.a2Status().earlyCallback.required_ns, "A2 provider stop was not sticky");
    }
    for (int i = 0; i < frames; ++i) {
      const float target = static_cast<float>(expected[i]);
      check(stage.delayDry(signal(pos + i)) == due[i] && std::abs(wet[i] - target) < 1e-6,
            "Provider loss changed delayed dry, staged wet or reserve audio");
      if (pos >= reserve + q) heard |= std::abs(wet[i]) > 1e-6;
    }
    const int submissions = live ? std::min((pos + frames) / q, loss / q + warm) : loss / q;
    if (pos >= loss)
      check(Access::submitted(stage) == static_cast<unsigned>(submissions),
            "Wrong submissions after independent A2 provider loss");
  }
  check(heard && slots.starts == starts && slots.live == 1 && p.latency_samples() == delay &&
        stage.latencySamples() == delay && !protection.dropouts.load() &&
        protection.protectedCpuBlocks.load() == 3, "Provider loss changed delay, lease or accounting");

  // Only fresh preparation may rearm. Revoke the new provider from inside
  // its first submission, without another outer callback or status read.
  slots.simulateNext = true;
  check(p.deserialize_plugin_state(p.serialize_plugin_state()), "Could not retry stopped A2");
  auto& retry = Access::stage(p, 0);
  check(slots.starts == starts + 1 && slots.live == 1 && !Access::submitted(retry) &&
        retry.a2ProviderActive() && p.latency_samples() == delay, "Fresh A2 preparation failed to rearm");
  Access::loseBetweenQuanta(retry, protection);
  std::cout << "simulated_provider_loss=" << (live ? "live" : "priming")
            << " delayed_cpu_samples=" << delay << " retry_submissions=" << Access::submitted(retry) << '\n';
}

// Observe a complete reserve history and delay, plus several live callbacks.
// A longer transport lead must not shrink the interval checked after recovery.
constexpr int delayBlocks = delay / t3k::GpuNam::blockSize;
constexpr int recoveryWindow = Access::historyBlocks + delayBlocks + 16;

// Miss blocks at and after a stop. Compare every sample with one CPU model
// that never stopped, and with a reserve that starts cold at the first stop.
// Each letter of the plan is one block from there on: F the full history,
// I fades to the reserve, H holds it, O fades back. After the plan only the
// full history may play. A final R means the shadow lost an input at the
// stop, so the reserve plays on without a second fade. After First::stale the
// shadow delivers the first block, but it lost an input 20 blocks before.
enum class First { provider, sibling, miss, stale };
void checkMisses(const Bytes& bytes, First first, std::string_view plan, bool reserveFails = false) {
  Host host(makeProcessor);
  auto& p = static_cast<Processor&>(*host.processor());
  p.loadCatalogAsset(bytes, true, false);
  p.setGpuRequested(true);
  slots.simulateNext = true;
  constexpr int q = t3k::GpuNam::blockSize, frames = q / 2;
  host.prepare(48000, frames, 2, 2);
  auto& stage = Access::stage(p, 0);
  auto& protection = Access::protection(p);
  const auto root = t3k::fixtures::Json::parse(bytes);
  auto full = nam::get_dsp(root.at("config").at("submodels").at(0).at("model"));
  auto cold = nam::get_dsp(root.at("config").at("submodels").at(0).at("model"));
  full->ResetAndPrewarm(48000, q);
  cold->ResetAndPrewarm(48000, q);
  const auto signal = [](int i) { return 0.125f * std::sin(0.051f * (i + 1)); };
  // The stop is found while the previous block completes.
  constexpr int start = Access::historyBlocks + delayBlocks + 6;
  unsigned misses = first == First::sibling;
  auto& stream = Access::stream(stage);
  stream.missAt = start;
  stream.missMask = 0;
  for (std::size_t i = 0; i < plan.size(); ++i)
    if (plan[i] == 'I' || plan[i] == 'H') {
      if (first != First::stale) stream.missMask |= 1ull << i;
      ++misses;
    }
  const bool lost = plan.back() == 'R';
  if (lost) stream.dropAt = first == First::stale ? start - 20 : start;
  if (first == First::stale) stream.shadowAt = start;
  int wrongBlocks = 0;
  auto* reserve = reserveFails ? &Access::failingReserve(stage) : nullptr;
  float last = 0;
  for (int block = 0; block < start + Access::historyBlocks + recoveryWindow; ++block) {
    if (block == start - 1 && first == First::provider) Access::setProviderActive(stage, false);
    if (block == start - 1 && first == First::sibling) protection.dropouts.store(1);
    std::array<NAM_SAMPLE, q> due{}, whole{}, warm{}, wet{};
    const int pos = block * q;
    for (int i = 0; i < q; ++i) if (pos >= delay) due[i] = signal(pos + i - delay);
    NAM_SAMPLE* in[]{due.data()};
    NAM_SAMPLE* a[]{whole.data()};
    NAM_SAMPLE* b[]{warm.data()};
    if (pos >= delay) full->process(in, a, q);
    if (block >= start) cold->process(in, b, q);
    if (reserve && block == start) reserve->fail = true;
    for (int offset = 0; offset < q; offset += frames) {
      for (int i = 0; i < frames; ++i) stage.input()[i] = signal(pos + offset + i);
      std::copy_n(Access::untimed(stage, frames, protection), frames, wet.data() + offset);
    }
    const auto step = block >= start && block - start < static_cast<int>(plan.size()) ? plan[block - start] : lost && block >= start ? 'R' : 'F';
    for (int i = 0; i < q; ++i) {
      const float t = static_cast<float>(i) / (q - 1), fade = t * t * (3.0f - 2.0f * t);
      const auto w = static_cast<float>(whole[i]), c = static_cast<float>(warm[i]);
      auto target = step == 'I' ? std::lerp(last, c, fade) : step == 'H' || step == 'R' ? c : step == 'O' ? std::lerp(c, w, fade) : w;
      // The failed slice is silent. The lost samples change the later reserve.
      if (reserve && block == start && i < frames) target = 0;
      const bool known = !reserve || step == 'F' || (block == start && i < frames);
      check(!known || std::abs(wet[i] - target) < (step == 'F' ? 1.7e-5f : 1e-6f), "A missed block was not bridged");
      check(std::abs(wet[i]) < 1.0f, "A missed block was heard");
    }
    last = static_cast<float>(wet[q - 1]);
    bool wrong = false;
    for (int i = 0; i < q; ++i) wrong |= std::abs(wet[i] - static_cast<float>(whole[i])) > 1.7e-5f;
    wrongBlocks += wrong;
  }
  std::cout << "bridge_plan=" << plan << " stale=" << (first == First::stale) << " wrong_blocks=" << wrongBlocks << '\n';
  check(wrongBlocks <= (lost ? static_cast<int>(Access::historyBlocks) : static_cast<int>(plan.size())),
        "The bridge lasted longer than the reserve needs for its history");
  check(protection.dropouts.load() == misses, "Wrong dropout count");
  const auto shadow = lost ? plan.size() : Access::historyBlocks + (reserveFails ? 1u : 0u);
  check(Access::submitted(stage) == start - 1 + shadow &&
        protection.protectedCpuBlocks.load() > 0 && Access::protectedDelivery(stage),
        "The shadow was not released after the reserve had its history");
}

// Hold or slow the shadow worker until its queue drops inputs, and stop the
// GPU at every point of the recovery, let it miss one block, or both, as an A2
// provider does. Whatever plays must be the full history, or the dropout must be
// reported before that callback and the reserve must become exact in time.
enum class Loss { stop, miss, missThenStop };
void checkDelayedResync(const Bytes& bytes, unsigned held, unsigned perBlock, Loss loss) {
  constexpr int q = t3k::GpuNam::blockSize;
  constexpr unsigned hold = Access::historyBlocks + delayBlocks + 6;
  bool late = false, exact = false, reported = false;
  for (unsigned stop = hold + 1; stop < hold + 2 * held + recoveryWindow; ++stop) {
    Host host(makeProcessor);
    auto& p = static_cast<Processor&>(*host.processor());
    p.loadCatalogAsset(bytes, true, false);
    p.setGpuRequested(true);
    slots.simulateNext = true;
    host.prepare(48000, q, 2, 2);
    auto& stage = Access::stage(p, 0);
    auto& protection = Access::protection(p);
    const auto tier = t3k::fixtures::Json::parse(bytes).at("config").at("submodels").at(0).at("model");
    auto full = nam::get_dsp(tier);
    full->ResetAndPrewarm(48000, q);
    auto& stream = Access::stream(stage);
    stream.lagging = std::make_unique<LaggingShadow>();
    auto& shadow = *stream.lagging;
    shadow.dsp = nam::get_dsp(tier);
    shadow.dsp->ResetAndPrewarm(48000, q);
    shadow.holdAt = hold;
    shadow.resumeAt = hold + held;
    shadow.perBlock = perBlock;
    const auto signal = [](int i) { return 0.125f * std::sin(0.051f * (i + 1)); };
    for (unsigned block = 0; block < stop + recoveryWindow; ++block) {
      if (block == stop + (loss == Loss::missThenStop) && loss != Loss::miss) Access::setProviderActive(stage, false);
      shadow.gpu = loss == Loss::miss ? block != stop : block < stop;
      const int pos = static_cast<int>(block) * q;
      std::array<NAM_SAMPLE, q> due{}, expected{};
      for (int i = 0; i < q; ++i) {
        stage.input()[i] = signal(pos + i);
        if (pos >= delay) due[i] = signal(pos + i - delay);
      }
      NAM_SAMPLE* in[]{due.data()};
      NAM_SAMPLE* out[]{expected.data()};
      if (pos >= delay) full->process(in, out, q);
      // This callback plays what the previous one staged.
      const bool coveredByDropout = protection.dropouts.load() && block <= stop + Access::historyBlocks + 2;
      const auto* wet = Access::untimed(stage, q, protection);
      bool wrong = false;
      for (int i = 0; i < q; ++i) wrong |= !(std::abs(wet[i] - expected[i]) < 1.7e-5f);
      check(!wrong || coveredByDropout, "A shadow played without its history after a delayed resync");
    }
    late |= shadow.resyncs && shadow.lastResync > shadow.lastDrop + 1;
    if (protection.dropouts.load()) reported = true;
    else exact = true;
  }
  // A shadow that never catches up can still cover one block right after the hold.
  check(late && reported && exact == (perBlock > 1 || loss == Loss::miss), "The delayed resync was not exercised");
}

// The missed block itself must never be heard, even while the delay line is
// still padding. The reserve then starts on the first due sample.
void checkMissDuringStartup(const Bytes& bytes, unsigned missAt, bool afterEdit) {
  Host host(makeProcessor);
  auto& p = static_cast<Processor&>(*host.processor());
  p.loadCatalogAsset(bytes, true, false);
  p.setGpuRequested(true);
  slots.simulateNext = true;
  constexpr int q = t3k::GpuNam::blockSize;
  host.prepare(48000, q, 2, 2);
  auto& protection = Access::protection(p);
  const auto signal = [](int i) { return 0.125f * std::sin(0.051f * (i + 1)); };
  const auto root = t3k::fixtures::Json::parse(bytes);
  auto control = nam::get_dsp(root.at("config").at("submodels").at(afterEdit ? 1 : 0).at("model"));
  control->ResetAndPrewarm(48000, q);
  if (!afterEdit) Access::stream(Access::stage(p, 0)).missAt = missAt;
  for (int block = 0; block < delayBlocks + 8; ++block) {
    if (afterEdit && block == 1) {
      slots.simulateNext = true;
      check(p.setBlockTier(p.catalogReplaceTarget(0).value(), p.restoreGeneration(), true), "Tier edit rejected");
      check(Access::stage(p, 0).startupPadding() == delay - q, "Tier edit restarted the padding");
      Access::stream(Access::stage(p, 0)).missAt = missAt;
    }
    auto& stage = Access::stage(p, 0);
    const int pos = block * q;
    std::array<NAM_SAMPLE, q> due{}, expected{};
    for (int i = 0; i < q; ++i) {
      stage.input()[i] = signal(pos + i);
      if (pos >= delay) due[i] = signal(pos + i - delay);
    }
    NAM_SAMPLE* in[]{due.data()};
    NAM_SAMPLE* out[]{expected.data()};
    if (pos >= delay) control->process(in, out, q);
    const auto* wet = Access::untimed(stage, q, protection);
    for (int i = 0; i < q; ++i)
      check(std::abs(wet[i] - expected[i]) < 1e-6, "A block missed during startup was heard");
  }
  check(protection.dropouts.load() == 1, "A miss during startup was not reported");
}

// A shadow that lost an input restarts without history. Do not play it after
// a stop: fade to the reserve and report a dropout. Once the shadow has a full
// history again, or if only the reserve still plays, the loss has no effect.
void checkLostShadowInput(const Bytes& bytes, int dropBeforeStop, bool faded) {
  Host host(makeProcessor);
  auto& p = static_cast<Processor&>(*host.processor());
  p.loadCatalogAsset(bytes, true, false);
  p.setGpuRequested(true);
  slots.simulateNext = true;
  constexpr int q = t3k::GpuNam::blockSize;
  host.prepare(48000, q, 2, 2);
  auto& stage = Access::stage(p, 0);
  auto& protection = Access::protection(p);
  constexpr int stop = recoveryWindow + 10;
  Access::stream(stage).dropAt = static_cast<unsigned>(stop + 1 - dropBeforeStop);
  for (int block = 0; block < stop + recoveryWindow; ++block) {
    if (block == stop) Access::setProviderActive(stage, false);
    for (int i = 0; i < q; ++i) stage.input()[i] = 0.125f * std::sin(0.051f * (block * q + i + 1));
    Access::untimed(stage, q, protection);
    const int seen = dropBeforeStop >= 0 ? stop : stop - dropBeforeStop;
    check(protection.dropouts.load() == (faded && block >= seen), "Lost shadow input was not reported at the stop");
  }
  const int shadow = !faded ? Access::historyBlocks : dropBeforeStop >= 0 ? 1 : 1 - dropBeforeStop;
  check(Access::submitted(stage) == static_cast<unsigned>(stop + shadow),
        "A shadow without history played on, or an exact one was abandoned");
}

// A new tier discards its first blocks and then takes over from the reserve.
// It must not start on a shadow without its history. A discarded one is unheard.
void checkLostShadowInputInHandoff(const Bytes& bytes, unsigned discarded) {
  Host host(makeProcessor);
  auto& p = static_cast<Processor&>(*host.processor());
  p.loadCatalogAsset(bytes, true, false);
  p.setGpuRequested(true);
  slots.simulateNext = true;
  constexpr int q = t3k::GpuNam::blockSize;
  constexpr unsigned edit = 12, first = Access::historyBlocks + t3k::a2::providerConfig.lead + 1;
  host.prepare(48000, q, 2, 2);
  auto& protection = Access::protection(p);
  auto control = nam::get_dsp(t3k::fixtures::Json::parse(bytes).at("config").at("submodels").at(1).at("model"));
  control->ResetAndPrewarm(48000, q);
  const auto signal = [](int i) { return 0.125f * std::sin(0.051f * (i + 1)); };
  for (unsigned block = 0; block < edit + first + 10; ++block) {
    if (block == edit) {
      slots.simulateNext = true;
      check(p.setBlockTier(p.catalogReplaceTarget(0).value(), p.restoreGeneration(), true), "Tier edit rejected");
      auto& stream = Access::stream(Access::stage(p, 0));
      stream.dropAt = first - 10;
      stream.shadowAt = first - discarded;
    }
    auto& stage = Access::stage(p, 0);
    const int pos = static_cast<int>(block) * q;
    std::array<NAM_SAMPLE, q> due{}, expected{};
    for (int i = 0; i < q; ++i) {
      stage.input()[i] = signal(pos + i);
      if (pos >= delay) due[i] = signal(pos + i - delay);
    }
    NAM_SAMPLE* in[]{due.data()};
    NAM_SAMPLE* out[]{expected.data()};
    if (block >= edit) control->process(in, out, q);
    const auto* wet = Access::untimed(stage, q, protection);
    for (int i = 0; i < q && block >= edit; ++i)
      check(std::abs(wet[i] - expected[i]) < 1.7e-5f, "A handoff left the reserve for a wrong signal");
  }
  check(protection.dropouts.load() == !discarded && Access::liveEngine(Access::stage(p, 0)) == !!discarded,
        "A handoff started on a shadow without its history, or a discarded one stopped it");
}

// Every stop of a live stage must stay on the full-history CPU signal. Then
// interrupt the warming period by a second stop, a tier edit or a prepare.
enum class Stop { provider, early, offline, sibling };
enum class Then { nothing, early, offline, sibling, reserveFails, reserveHalfDone, reserveStaysNan, tier, prepare };
void checkExactStop(const Bytes& bytes, Stop stop, Then then) {
  Host host(makeProcessor);
  auto& p = static_cast<Processor&>(*host.processor());
  p.loadCatalogAsset(bytes, true, false);
  p.setGpuRequested(true);
  constexpr int q = t3k::GpuNam::blockSize, frames = 32;
  const auto root = t3k::fixtures::Json::parse(bytes);
  const auto signal = [](int i) { return 0.125f * std::sin(0.051f * (i + 1)); };
  const auto run = [&](int stopAt, int end) {
    auto& stage = Access::stage(p, 0);
    auto& protection = Access::protection(p);
    auto control = nam::get_dsp(root.at("config").at("submodels").at(0).at("model"));
    control->ResetAndPrewarm(48000, q);
    float worst = 0;
    std::uint64_t stamp = 900'000'000;
    auto* reserve = then == Then::reserveFails || then == Then::reserveHalfDone || then == Then::reserveStaysNan
                        ? &Access::failingReserve(stage) : nullptr;
    if (then == Then::reserveHalfDone) reserve->fault = Access::Fault::throwsLate;
    if (then == Then::reserveStaysNan) reserve->fault = Access::Fault::nan;
    for (int pos = 0; pos < end; pos += frames) {
      const bool now = pos == stopAt;
      if (now && stop == Stop::provider) Access::setProviderActive(stage, false);
      if (now && stop == Stop::sibling) protection.dropouts.store(1);
      const bool later = stopAt >= 0 && pos == stopAt + 10 * q;
      // The provider claims to be healthy again at each later stop.
      if (later) Access::setProviderActive(stage, true);
      if (later && then == Then::sibling) protection.dropouts.store(1);
      // Drop a slice of the last warming block, too late to be forgotten.
      if (reserve && pos == stopAt + Access::historyBlocks * q) reserve->fail = true;
      stamp += (now && stop == Stop::early) || (later && then == Then::early) ? 1000 : 700'000;
      const bool offline = stopAt >= 0 && ((stop == Stop::offline && pos >= stopAt) ||
                                          (then == Then::offline && pos >= stopAt + 10 * q));
      stage.beginA2Callback(stamp, frames, !offline);
      std::array<NAM_SAMPLE, frames> due{}, expected{};
      for (int i = 0; i < frames; ++i) {
        stage.input()[i] = signal(pos + i);
        if (pos >= delay) due[i] = signal(pos + i - delay);
      }
      NAM_SAMPLE* in[]{due.data()};
      NAM_SAMPLE* out[]{expected.data()};
      if (pos >= delay) control->process(in, out, frames);
      const auto* wet = stage.process(frames, protection, frames);
      for (int i = 0; i < frames; ++i) worst = std::max(worst, static_cast<float>(std::abs(wet[i] - expected[i])));
    }
    return worst;
  };
  slots.simulateNext = true;
  host.prepare(48000, frames, 2, 2);
  const int stopAt = delay + 3 * q + frames;
  const bool whole = then != Then::tier && then != Then::prepare;
  const bool fails = then == Then::reserveFails || then == Then::reserveHalfDone;
  const bool never = then == Then::reserveStaysNan;
  constexpr int completeRun = Access::historyBlocks + recoveryWindow;
  const auto worst = run(stopAt, stopAt + (whole ? completeRun : 10) * q);
  // -95 dBFS over the whole stream, including both switches.
  check(worst < 1.7e-5f, "A GPU stop changed the audio");
  check(Access::protectedDelivery(Access::stage(p, 0)) && !Access::stage(p, 0).a2ProviderActive() &&
        Access::protection(p).dropouts.load() == (stop == Stop::sibling || then == Then::sibling), "Wrong status after a GPU stop");
  if (whole) {
    const int shadowBlocks = never ? completeRun : (fails ? 2 : 1) * Access::historyBlocks;
    check(Access::submitted(Access::stage(p, 0)) == static_cast<unsigned>(stopAt / q + shadowBlocks),
          "The shadow was not released after the reserve had its history");
  } else if (then == Then::prepare) {
    slots.simulateNext = true;
    host.prepare(48000, frames, 2, 2);
    check(Access::stage(p, 0).a2ProviderActive() && !Access::protection(p).dropouts.load() &&
          run(-1, delay + 20 * q) < 1.7e-5f, "Prepare during warming did not start a clean stream");
  } else {
    check(p.setBlockTier(p.catalogReplaceTarget(0).value(), p.restoreGeneration(), true) &&
          p.latency_samples() == delay && Access::stage(p, 0).startupPadding() == 0,
          "Tier edit during warming lost the running delay");
    auto& edited = Access::stage(p, 0);
    // A tier edit preserves the 32-frame host buffer. Feed the entire
    // recovery window in host slices, including every model quantum.
    static_assert(q % frames == 0);
    check(edited.chunkSize() == frames, "Tier edit changed the prepared buffer size");
    for (int pos = 0; pos < recoveryWindow * q; pos += frames) {
      for (int i = 0; i < frames; ++i) edited.input()[i] = signal(pos + i);
      const auto* wet = Access::untimed(edited, frames, Access::protection(p));
      check(std::all_of(wet, wet + frames, [](auto x) { return std::isfinite(x); }), "Nonfinite tier edit");
    }
    check(!Access::protection(p).dropouts.load(), "Tier edit during warming reported a dropout");
  }
}

void checkEarlyHistory(const Bytes& bytes) {
  Host host(makeProcessor);
  auto& p = static_cast<Processor&>(*host.processor());
  for (int i = 0; i < 4; ++i) p.loadCatalogAsset(bytes, true, true);
  tier(p, true); // The undo target predates both preparation and GPU opt-in.
  p.setGpuRequested(true);
  host.prepare(48000, 64, 2, 2);
  check(p.undoChain() && !p.blockTierOptions(3)->high() && slots.live == 4 &&
        p.latency_samples() == 4 * delay, "Pre-prepare undo lost a replacement delay");
  check(p.redoChain() && p.blockTierOptions(3)->high() && slots.live == 4 &&
        p.latency_samples() == 4 * delay, "Prepared redo lost a replacement delay");
}

// Keep the same independent model and sample clock across rig publication.
void checkDelayed(Processor& p, nam::DSP& reference, int start, int end) {
  auto& stage = Access::stage(p, 3);
  std::array<NAM_SAMPLE, 64> input{}, expected{};
  NAM_SAMPLE* in[]{input.data()};
  NAM_SAMPLE* out[]{expected.data()};
  const auto signal = [](int i) { return 0.125f * std::sin(0.051f * (i + 1)); };
  bool heard = false;
  while (start < end) {
    const int limit = start < delay ? std::min(delay, end) : end;
    const int frames = std::min(64, limit - start);
    const auto padding = stage.startupPadding();
    for (int i = 0; i < frames; ++i) {
      stage.input()[i] = signal(start + i);
      input[i] = start < delay ? 0.0f : signal(start + i - delay);
    }
    if (start >= delay) reference.process(in, out, frames);
    const auto* wet = Access::untimed(stage, frames, Access::protection(p));
    for (int i = 0; i < frames; ++i) {
      const float due = start < delay ? 0.0f : signal(start + i - delay);
      const bool dryOk = stage.delayDry(signal(start + i)) == due;
      const bool wetOk = std::abs(wet[i] - expected[i]) < 1e-6;
      if (!dryOk || !wetOk) {
        const char* path = dryOk ? "wet" : wetOk ? "dry" : "dry and wet";
        throw std::runtime_error(std::string("Delayed ") + path + " mismatch at sample " +
                                 std::to_string(start + i));
      }
      heard |= std::abs(wet[i]) > 1e-6;
    }
    check(padding == static_cast<size_t>(std::max(0, delay - start)), "Serial startup padding restarted");
    start += frames;
  }
  check(heard && !stage.gpuDelivery().gpu_blocks && !stage.gpuDelivery().cpu_fallback_blocks,
        "Silent output or synthetic delivery");
}

std::unique_ptr<nam::DSP> checkReserve(Processor& p, const Bytes& bytes, size_t child, int start = 0) {
  auto& stage = Access::stage(p, 3);
  check(!stage.a2Prepared() && stage.latencySamples() == delay && p.latency_samples() == 4 * delay &&
        stage.a2Status().tier->index == child, "Reserve lost selected tier or PDC");
  const auto root = t3k::fixtures::Json::parse(bytes.begin(), bytes.end());
  auto reference = nam::get_dsp(root.at("config").at("submodels").at(child).at("model"));
  reference->ResetAndPrewarm(48000, t3k::GpuNam::blockSize);
  auto& protection = Access::protection(p);
  const auto guard = protection.dropouts.load();
  const auto protectedBlocks = protection.protectedCpuBlocks.load();
  checkDelayed(p, *reference, start, std::max(start, delay) + 1024);
  check(protection.dropouts.load() == guard &&
        protection.protectedCpuBlocks.load() == protectedBlocks + (guard ? 1024 / t3k::GpuNam::blockSize : 0),
        "Silent, dropped or incorrectly reported CPU reserve");
  return reference;
}

void checkHeldReader(const Bytes& bytes, bool tripDuringHandoff) {
  Host host(makeProcessor);
  auto& p = four(host, bytes);
  const auto starts = slots.starts, stops = slots.stops;
  const auto attempts = slots.attempts, full = slots.full;
  const auto generation = p.restoreGeneration();
  const auto old = p.catalogReplaceTarget(3)->identity;
  auto settings = p.blockSettings(1).value();
  settings.input = 0.4f;
  std::unique_ptr<nam::DSP> reference;
  constexpr int cut = delay + 1024 + 37;
  {
    // This same-thread reader cannot leave until the 20 ms wait expires
    // and the replacement has rendered on its delayed CPU reserve.
    Access::Read held(p);
    check(p.setBlockSettings(1, settings), "Could not retain prior rig");
    tier(p, true);
    check(slots.attempts == attempts + 1 && slots.full == full + 1 &&
          slots.stops == stops && slots.starts == starts && slots.live == 4 && !old.expired(),
          "Reader timeout tore down or started a node");
    reference = checkReserve(p, bytes, 1);
    checkDelayed(p, *reference, delay + 1024, cut);
  }
  check(slots.stops == stops, "Reader exit destroyed the old node");
  const auto before = p.serialize_plugin_state();
  const auto reserve = p.catalogReplaceTarget(3)->identity;
  settings.input = 0.6f;
  slots.simulateNext = true;
  check(p.setBlockSettings(1, settings) && slots.stops == stops + 1 && slots.live == 4 &&
        slots.attempts == attempts + 2 && slots.full == full + 1 && slots.starts == starts + 1 &&
        Access::stage(p, 3).a2Prepared(), "Unrelated edit missed the deferred capacity retry");
  const auto promotedTarget = p.catalogReplaceTarget(3).value();
  const bool staleClickAccepted = p.setBlockTier({3, reserve}, p.restoreGeneration(), true);
  check(staleClickAccepted && old.expired() && !reserve.expired() &&
        reserve.lock() == promotedTarget.identity.lock() &&
        Access::cachedModelMatches(p) &&
        Access::stage(p, 3).a2Status().tier->index == 1 && p.latency_samples() == 4 * delay &&
        p.restoreGeneration() == generation, "Deferred promotion lost ownership, tier, PDC or generation");
  if (tripDuringHandoff) {
    // A sibling trips protection during a partial block. The reserve must
    // continue at the same phase, without a transition fade or resubmission.
    checkDelayed(p, *reference, cut, cut + delay);
    const auto submitted = Access::submitted(Access::stage(p, 3));
    Access::protection(p).dropouts.store(1);
    checkDelayed(p, *reference, cut + delay, cut + 3 * delay);
    check(submitted == delay / t3k::GpuNam::blockSize && Access::submitted(Access::stage(p, 3)) == submitted &&
          !Access::liveEngine(Access::stage(p, 3)) &&
          p.gpuStatus().dropoutBlocks == 1 && p.gpuStatus().protectedCpuBlocks == 2 * delay / t3k::GpuNam::blockSize - 1 &&
          slots.live == 4 && p.latency_samples() == 4 * delay, "Guarded handoff lost audio or accounting");
    return;
  }
  // A2 needs 6,346 preceding samples (50 quanta), plus transport and
  // adapter delay. The first submitted quantum begins 37 samples before cut.
  constexpr int join = cut - 37 + delay + 50 * t3k::GpuNam::blockSize;
  checkDelayed(p, *reference, cut, join - 1);
  check(!Access::liveEngine(Access::stage(p, 3)) && Access::submitted(Access::stage(p, 3)) == 50 + t3k::a2::providerConfig.lead,
        "Premature switch or missing submissions during handoff");
  checkDelayed(p, *reference, join - 1, join + 59);
  check(Access::liveEngine(Access::stage(p, 3)) && Access::submitted(Access::stage(p, 3)) == 51 + t3k::a2::providerConfig.lead,
        "Promoted engine did not take over at the warmed boundary");
  checkDelayed(p, *reference, join + 59, join + 2048 + 19);
  check(slots.live == 4 && p.latency_samples() == 4 * delay && !p.gpuStatus().dropoutBlocks &&
        !p.gpuStatus().protectedCpuBlocks, "Promotion changed capacity, PDC or protection");
  const auto promoted = p.catalogReplaceTarget(3)->identity;
  roundTrip(p, before);
  check(!promoted.expired(), "Undo or redo restarted the promoted sibling");

  const auto priorAttempts = slots.attempts;
  const auto peer = p.catalogReplaceTarget(2)->identity;
  {
    Access::Read held(p);
    p.loadCatalogAsset(t3k::fixtures::a2SignalBytes(0.5f), true, false, p.catalogReplaceTarget(3));
    check(p.moveBlock(3, 2) && slots.attempts == priorAttempts + 1 && !promoted.expired() &&
          !Access::stage(p, 2).a2Prepared(), "Moving a reserve retried before reclamation");
  }
  settings.input = 0.5f;
  check(p.setBlockSettings(1, settings) && slots.attempts == priorAttempts + 2 && slots.live == 4 &&
        Access::stage(p, 2).a2Prepared() && p.blockTierOptions(2)->high() && promoted.expired() &&
        peer.lock() == p.catalogReplaceTarget(3)->identity.lock() && p.latency_samples() == 4 * delay,
        "Deferred retry did not follow the moved replacement");
}

void checkGpuToggleReclaimsRetired(const Bytes& bytes) {
  Host host(makeProcessor);
  auto& p = four(host, bytes);
  const auto starts = slots.starts;
  const auto attempts = slots.attempts;
  const auto stops = slots.stops;
  {
    // Keep the four leased GPU stages alive through the timed reclamation
    // attempt made by the CPU selection, then release the reader.
    Access::Read held(p);
    p.setGpuRequested(false);
    check(!p.gpuStatus().requested && slots.starts == starts && slots.live == 4 &&
          slots.stops == stops, "GPU disable reclaimed a rig with a held reader");
  }
  p.setGpuRequested(true);
  check(p.gpuStatus().requested && slots.attempts == attempts + 4 && slots.starts == starts + 4 &&
        slots.live == 4 && slots.stops == stops + 4 && p.latency_samples() == 4 * delay,
        "GPU re-enable admitted before reclaiming the retired four-lease rig");
  for (std::size_t i = 0; i < 4; ++i)
    check(Access::stage(p, i).a2Prepared(), "GPU re-enable left an undelayed stage");
}

void checkGpuToggleAcrossTimeout(const Bytes& bytes) {
  Host host(makeProcessor);
  auto& p = four(host, bytes);
  const auto starts = slots.starts;
  const auto attempts = slots.attempts;
  const auto full = slots.full;
  const auto stops = slots.stops;
  {
    // Keep the four leased GPU stages alive through the timed reclamation
    // attempts made by both selections. The second selection must leave
    // durable delayed CPU reserves instead of silently losing its retry.
    Access::Read held(p);
    p.setGpuRequested(false);
    p.setGpuRequested(true);
    check(p.gpuStatus().requested && slots.attempts == attempts + 4 &&
          slots.full == full + 4 && slots.starts == starts && slots.live == 4 &&
          slots.stops == stops && p.latency_samples() == 4 * delay,
          "GPU re-enable lost delayed reserves after a held reader timeout");
    for (std::size_t i = 0; i < 4; ++i)
      check(!Access::stage(p, i).a2Prepared() &&
            Access::stage(p, i).a2PreparationReason() == "stream_capacity",
            "GPU re-enable did not retain a capacity reserve");
    check(!p.serviceA2Control() && slots.attempts == attempts + 4 && slots.live == 4,
          "A2 service retried while the reader was held");
  }
  check(p.serviceA2Control() && p.gpuStatus().requested && slots.attempts == attempts + 8 &&
        slots.full == full + 4 && slots.starts == starts + 4 && slots.live == 4 &&
        slots.stops == stops + 4 && p.latency_samples() == 4 * delay,
        "A2 service did not recover the four delayed slots once");
  for (std::size_t i = 0; i < 4; ++i)
    check(Access::stage(p, i).a2Prepared(), "A2 service left an unprepared stage");
  check(!p.serviceA2Control() && slots.attempts == attempts + 8 && slots.starts == starts + 4,
        "A2 service retried an already recovered rig");
}

void checkGpuToggleCancelled(const Bytes& bytes, bool dropout) {
  Host host(makeProcessor);
  auto& p = four(host, bytes);
  const auto attempts = slots.attempts;
  {
    Access::Read held(p);
    p.setGpuRequested(false);
    p.setGpuRequested(true);
    if (dropout) Access::protection(p).dropouts.store(1);
    else p.setGpuRequested(false);
    check(!p.serviceA2Control() && slots.live == 4, "A live reader lost its GPU stages");
  }
  p.serviceA2Control();
  check(!p.serviceA2Control() && !slots.live && slots.attempts == attempts + 4 &&
        p.gpuStatus().requested == dropout && p.latency_samples() == (dropout ? 4 * delay : 0),
        "A deferred promotion outlived a CPU selection or a dropout guard");
}

void processHostContext(Host& host, int frames, pulp::format::ProcessContext context, int offset,
                        std::vector<float>* captured = nullptr) {
  Access::pace(static_cast<Processor&>(*host.processor()), frames);
  pulp::audio::Buffer<float> source(2, frames), rendered(2, frames);
  for (int i = 0; i < frames; ++i)
    source.channel(0)[i] = source.channel(1)[i] = 0.07f * std::sin(0.13f * (offset + i));
  const auto input = std::as_const(source).view();
  auto output = rendered.view();
  host.process(output, input, context);
  for (int i = 0; i < frames; ++i) {
    check(std::isfinite(rendered.channel(0)[i]), "Non-finite observed-host audio");
    if (captured) captured->push_back(rendered.channel(0)[i]);
  }
}

void processHostBlock(Host& host, int frames, bool offline = false, bool reset = false, int offset = 0) {
  pulp::format::ProcessContext context{};
  context.num_samples = frames;
  context.reset_requested = reset;
  if (offline) context.process_mode = pulp::format::ProcessMode::Offline;
  processHostContext(host, frames, context, offset);
}

void checkMatchingCallbacks(Host& host, int frames, size_t index = 0) {
  auto& p = static_cast<Processor&>(*host.processor());
  // Run beyond the 50 history quanta, transport lead and adapter delay.
  // An inherited partial quantum must neither lose nor add a submission.
  constexpr int quanta = 60;
  const auto submitted = Access::submitted(Access::stage(p, index));
  for (int i = 0; i < quanta * t3k::GpuNam::blockSize; i += frames)
    processHostBlock(host, frames);
  auto& stage = Access::stage(p, index);
  check(Access::submitted(Access::stage(p, index)) == submitted + quanta && Access::liveEngine(stage) &&
        stage.a2ProviderActive() && !Access::protectedDelivery(stage) &&
        !p.gpuStatus().dropoutBlocks, "Matching callbacks did not sustain simulated delivery");
}

// A lost observation stops GPU delivery. Only an actual offline host can
// wait for a worker while the delayed CPU reserve rebuilds its history.
void checkObservedStopMode(const Bytes& bytes) {
  enum class Event { size, mismatch, oversized, unsupported, stale, offline };
  unsigned failures = 0;
  for (const auto& [event, label] : {
           std::pair{Event::size, "size"},
           {Event::mismatch, "reported frames"}, {Event::oversized, "above ceiling"},
           {Event::unsupported, "unsupported size"}, {Event::stale, "stale token"},
           {Event::offline, "offline"}}) {
    Host host(makeObservedProcessor);
    auto& p = static_cast<Processor&>(*host.processor());
    p.loadCatalogAsset(bytes, true, false);
    p.setGpuRequested(true);
    host.prepare(48000, 128, 2, 2);
    slots.simulateNext = true;
    for (int i = 0; i < 4; ++i) processHostBlock(host, 64);
    Access::awaitIdle(p);
    checkMatchingCallbacks(host, 64);
    auto& stage = Access::stage(p, 0);
    const auto before = Access::submitted(stage);
    pulp::format::ProcessContext context{};
    int frames = 64;
    switch (event) {
      case Event::size: frames = 128; break;
      case Event::mismatch: context.num_samples = 32; break;
      case Event::oversized: frames = 256; break;
      case Event::unsupported: frames = 96; break;
      case Event::stale: Access::replaceObservation(p, frames); break;
      case Event::offline: context.process_mode = pulp::format::ProcessMode::Offline; break;
    }
    if (!context.num_samples) context.num_samples = frames;
    processHostContext(host, frames, context, 0);
    // The first call may complete no model quantum. Finish it in the same
    // mode, then allow a new observation to arrive during the whole handover.
    if (frames < 128) processHostContext(host, frames, context, frames);
    for (int i = 0; i < 120; ++i) processHostBlock(host, 64);
    const auto& stream = Access::stream(stage);
    const auto status = p.gpuStatus();
    if (!Access::shadowContinuedWithoutGpu(stage, before) || stream.shadowOnly != Access::historyBlocks ||
        stream.offlineShadow != unsigned(event == Event::offline) || status.a2Refusal != "delivery_stopped" ||
        t3k::describeGpuStatus(status).find("Using CPU") == std::string::npos || p.latency_samples() != delay) {
      std::cerr << "Incorrect A2 stop for " << label << ": shadow=" << stream.shadowOnly
                << " offline=" << stream.offlineShadow << " status=" << t3k::describeGpuStatus(status) << '\n';
      ++failures;
    }
  }
  check(!failures, "Only an offline render may wait on the A2 worker");
}

// A seek or wall-time-independent pause changes the input stream, not the
// shape of an established audio callback. With no control service, compare
// the complete processor output with an uninterrupted run and the delayed
// stage output with the selected NAM running on the CPU.
void checkTransportContinuity(const Bytes& bytes, bool high = false) {
  for (const int frames : {32, 64, 128}) {
    const auto render = [&](bool events, bool restart = false) {
      Host host(makeObservedProcessor);
      auto& p = static_cast<Processor&>(*host.processor());
      p.loadCatalogAsset(bytes, true, false);
      if (p.blockTierOptions(0).value().high() != high)
        check(p.setBlockTier(p.catalogReplaceTarget(0).value(), p.restoreGeneration(), high),
              "Failed to select the restart fixture tier");
      p.setGpuRequested(true);
      host.prepare(48000, 128, 2, 2);
      check(!Access::simulateGap(p, std::chrono::seconds(10)) && !slots.live,
            "Preparation without callbacks triggered a restart");
      const auto root = t3k::fixtures::Json::parse(bytes);
      auto reference = nam::get_dsp(root.at("config").at("submodels").at(high ? 1 : 0).at("model"));
      reference->ResetAndPrewarm(48000, t3k::GpuNam::blockSize);
      std::array<NAM_SAMPLE, delay> ring{};
      std::array<NAM_SAMPLE, 128> due{}, expected{};
      NAM_SAMPLE* input[]{due.data()};
      NAM_SAMPLE* output[]{expected.data()};
      std::vector<float> audio;
      int position = 0;
      bool heard = false;
      const auto step = [&](pulp::format::ProcessContext ctx) {
        ctx.num_samples = frames;
        processHostContext(host, frames, ctx, position, &audio);
        auto& stage = Access::stage(p, 0);
        for (int i = 0; i < frames; ++i)
          due[i] = std::exchange(ring[(position + i) % delay], stage.input()[i]);
        if (position >= delay) reference->process(input, output, frames);
        for (int i = 0; i < frames; ++i) {
          check(std::abs(Access::output(stage)[i] - expected[i]) < 1e-6,
                "Transport event changed delayed CPU history");
          heard |= std::abs(expected[i]) > 1e-6;
        }
        position += frames;
      };
      {
        auto held = Access::holdControl(p);
        slots.simulateNext = true;
        for (int i = 0; i < 4; ++i) step({});
      }
      Access::awaitIdle(p);
      for (int i = 0; i < 64 * 128 / frames; ++i) step({});
      auto& stage = Access::stage(p, 0);
      const auto token = Access::observation(p);
      const auto starts = slots.starts;
      const auto submitted = Access::submitted(stage);
      check(token && heard && Access::liveEngine(stage), "Transport test did not reach live delivery");
      if (restart) {
        // Pause on a partial quantum, then cover 160 ms including warmup
        // and the first real handoff. Use a continuous signal, so an
        // inserted silence or an incorrect ring position is observable.
        step({});
        check(Access::simulateGap(p, std::chrono::seconds(10)) && !slots.live,
              "Long pause did not retire the provider");
        {
          auto held = Access::holdControl(p);
          slots.simulateNext = true;
          for (int i = 0; i < 4; ++i) step({});
        }
        Access::awaitIdle(p);
        auto& resumed = Access::stage(p, 0);
        constexpr unsigned hidden = Access::historyBlocks + t3k::a2::providerConfig.lead;
        static_assert(Access::historyBlocks == 50);
        check(!Access::liveEngine(resumed) && resumed.a2Status().tier &&
              resumed.a2Status().tier->index == static_cast<unsigned>(high),
              "Resume lost its selected tier or skipped the running delay");
        for (int i = 0; i < 60 * 128 / frames; ++i) {
          step({});
          check(Access::liveEngine(resumed) == (Access::submitted(resumed) > hidden),
                "GPU handoff skipped the history window or played too early");
        }
        check(Access::liveEngine(Access::stage(p, 0)) && p.latency_samples() == delay &&
              !p.gpuStatus().dropoutBlocks, "Resume did not sustain aligned delivery");
        return audio;
      }
      for (int callback = 0; callback < 64; ++callback) {
        pulp::format::ProcessContext ctx{};
        if (events) {
          ctx.is_playing = callback != 8 && callback != 11;
          ctx.transport_jump = callback == 1 || callback == 5 || (callback >= 16 && callback < 32);
          ctx.ordinary_loop_wrap = callback == 5;
          ctx.reset_requested = callback == 3 || callback == 9 || callback == 18;
          // Advance only the injected monotonic clock, never sleep in process.
          if (callback == 9) Access::pace(p, 4800);
          if (callback == 12) Access::pace(p, 19200);
        }
        step(ctx);
        const auto& stream = Access::stream(stage);
        check(Access::observation(p) == token && &Access::stage(p, 0) == &stage && slots.starts == starts &&
              stage.a2ProviderActive() && Access::liveEngine(stage) && !stream.shadowOnly && !stream.offlineShadow &&
              stream.submitted == submitted + (callback + 1) * frames / 128 &&
              p.gpuStatus().a2Refusal.empty() && p.latency_samples() == delay,
              "Seek, reset, wrap or pause stopped an unchanged live shape");
      }
      return audio;
    };
    const auto uninterrupted = render(false);
    check(render(true) == uninterrupted, "Transport changed the audio samples");
    (void)render(false, true);
  }
}

void checkObservedHost(const Bytes& bytes) {
  // Catch preference leakage even on machines where the saved tier is Lite.
  Host fixed(makeProcessor);
  check(Access::isolated(static_cast<Processor&>(*fixed.processor())), "Fixed host reads user preferences");
  for (const auto [ceiling, frames] : {std::pair{8192, 128}, std::pair{4096, 64}, std::pair{128, 32}}) {
    Host host(makeObservedProcessor);
    auto& p = static_cast<Processor&>(*host.processor());
    check(Access::isolated(p), "Observed host reads user preferences");
    p.loadCatalogAsset(bytes, true, false);
    p.setGpuRequested(true);
    const auto attempts = slots.attempts;
    host.prepare(48000, ceiling, 2, 2);
    check(p.latency_samples() == delay && slots.attempts == attempts,
          "Allocation ceiling was treated as measured audio");
    for (int size : {32, 64, 32, 32, 64, 32, 16, 12}) processHostBlock(host, size);
    for (int i = 0; i < 5; ++i) processHostBlock(host, frames, true);
    check(!Access::observation(p) && !p.gpuStatus().activeA2GpuStages && slots.attempts == attempts,
          "Unstable or offline host admitted");
    for (int i = 0; i < 3; ++i) processHostBlock(host, frames);
    processHostBlock(host, frames, false, true);
    for (int i = 0; i < 3; ++i) processHostBlock(host, frames);
    check(!Access::observation(p) && slots.attempts == attempts, "Stale callbacks survived reset");
    pulp::format::ProcessContext jump{};
    jump.num_samples = frames;
    jump.transport_jump = true;
    processHostContext(host, frames, jump, 0);
    for (int i = 0; i < 2; ++i) processHostBlock(host, frames);
    check(!Access::observation(p) && slots.attempts == attempts, "Stale callbacks survived seek");
    slots.simulateNext = true;
    for (int i = 0; i < 2; ++i) processHostBlock(host, frames);
    Access::awaitIdle(p);
    check(t3k::a2::ObservedBlock::frames(Access::observation(p)) == frames &&
          p.gpuStatus().a2Refusal.empty() && slots.attempts == attempts + 1 && slots.live == 1,
          "A stable actual callback shape did not promote a saved preference without an editor");
    check(p.latency_samples() == delay, "Observed shape changed the playing delay");
    checkMatchingCallbacks(host, frames);
    const auto submitted = Access::submitted(Access::stage(p, 0));
    processHostBlock(host, frames / 2);
    check(p.gpuStatus().a2Refusal == "delivery_stopped",
          "A split callback kept the previous measured shape");
    processHostBlock(host, ceiling);
    check(slots.attempts == attempts + 1 && Access::shadowContinuedWithoutGpu(Access::stage(p, 0), submitted),
          "A size change rearmed a stopped provider");
    p.setGpuRequested(false);
    host.prepare(48000, ceiling, 2, 2);
    check(!p.gpuStatus().available && p.latency_samples() == 0, "Reprepare kept stale eligibility");
    for (int i = 0; i < 4; ++i) processHostBlock(host, frames);
    check(p.gpuStatus().available && !p.gpuStatus().requested && !slots.live,
          "CPU mode did not expose a valid observed cell before GPU selection");
    slots.simulateNext = true;
    // Cache a known refusal before starting the valid 32/64-frame provider.
    slots.refuse128 = frames != 128;
    p.setGpuRequested(true);
    check(slots.live == 1 && slots.attempts == attempts + 2, "Fresh explicit opt-in lost the observed size");
    checkMatchingCallbacks(host, frames);
    const auto beforeOffline = Access::submitted(Access::stage(p, 0));
    processHostBlock(host, frames, true);
    processHostBlock(host, 128, true);
    check(Access::shadowContinuedWithoutGpu(Access::stage(p, 0), beforeOffline), "Offline render used a realtime provider");
    check(p.gpuStatus().a2Refusal == "delivery_stopped" && !p.serviceA2Control(),
          "Offline render lost the provider stop latch");
    // A different measured row must not hide or restart a stopped provider.
    for (int i = 0; i < 4; ++i) processHostBlock(host, 128);
    check(p.gpuStatus().a2Refusal == "delivery_stopped" && !p.serviceA2Control() &&
          Access::shadowContinuedWithoutGpu(Access::stage(p, 0), beforeOffline),
          "A new callback size changed stopped delivery");
    slots.refuse128 = false;
  }
}

void checkObservedStaleTier(const Bytes& bytes) {
  check(!slots.live, "Leaked slot before stale-tier case");
  slots.failStart = false;
  slots.refuse128 = false;
  slots.simulateAll = false;
  slots.simulateNext = false;
  Host host(makeObservedProcessor);
  auto& p = static_cast<Processor&>(*host.processor());
  p.loadCatalogAsset(bytes, true, false);
  p.setGpuRequested(true);
  host.prepare(48000, 4096, 2, 2);
  int position = 0;
  slots.simulateNext = true;
  for (int i = 0; i < 4; ++i) {
    processHostBlock(host, 64, false, false, position);
    position += 64;
  }
  for (int i = 0; i < 2; ++i) {
    processHostBlock(host, 64, false, false, position);
    position += 64;
  }
  Access::awaitIdle(p);
  checkMatchingCallbacks(host, 64);
  position += 60 * t3k::GpuNam::blockSize;
  auto& playing = Access::stage(p, 0);
  check(t3k::a2::ObservedBlock::frames(Access::observation(p)) == 64 &&
        slots.live == 1 && playing.a2Prepared() && playing.a2ProviderActive() &&
        Access::liveEngine(playing) &&
        playing.startupPadding() == 0 && p.latency_samples() == delay,
        "Could not warm the observed Lite stream before the stale tier edit");
  const auto starts = slots.starts, stops = slots.stops;
  slots.duringStart = [&] {
    processHostBlock(host, 256, false, false, position);
    position += 256;
  };
  const auto target = p.catalogReplaceTarget(0).value();
  check(p.setBlockTier(target, p.restoreGeneration(), true), "Observed stale tier edit refused");
  slots.duringStart = {};
  auto& replacement = Access::stage(p, 0);
  check(slots.starts == starts + 1 && slots.stops == stops + 2 && !slots.live &&
        replacement.a2PreparationReason() == "waiting_host_shape" &&
        replacement.startupPadding() == 0 && replacement.latencySamples() == delay &&
        p.latency_samples() == delay &&
        p.gpuStatus().a2Refusal == "waiting_host_shape" &&
        Access::observation(p) == 0 && Access::observing(p),
        "Stale callback shape discarded the playing tier handoff");
  slots.simulateNext = false;
}

void checkObservedFifth(const Bytes& bytes) {
  check(!slots.live, "Leaked slot before fifth case");
  slots.failStart = false;
  slots.refuse128 = false;
  slots.simulateNext = false;
  slots.simulateAll = true;
  Host host(makeObservedProcessor);
  auto& p = static_cast<Processor&>(*host.processor());
  for (int i = 0; i < 5; ++i) p.loadCatalogAsset(bytes, true, true);
  p.setGpuRequested(true);
  const auto attempts = slots.attempts, starts = slots.starts, full = slots.full;
  host.prepare(48000, 4096, 2, 2);
  int position = 0;
  for (int i = 0; i < 4; ++i) {
    processHostBlock(host, 64, false, false, position);
    position += 64;
  }
  Access::awaitIdle(p);
  check(t3k::a2::ObservedBlock::frames(Access::observation(p)) == 64 &&
        slots.attempts == attempts + 4 && slots.starts == starts + 4 && slots.full == full &&
        slots.live == 4 && p.latency_samples() == 4 * delay &&
        p.gpuStatus().a2Refusal == "stream_capacity" &&
        p.gpuStatus().problem == "Four A2 positions are already occupied. Using CPU." &&
        Access::stage(p, 4).latencySamples() == 0 &&
        !Access::stage(p, 4).a2Prepared(),
        "Observed admission added a fifth delay or lost the capacity refusal");
  for (int i = 0; i < 4; ++i)
    check(Access::stage(p, i).a2Prepared() && Access::stage(p, i).a2ProviderActive(),
          "Observed four-stream admission did not start every eligible provider");
  const auto identity = p.catalogReplaceTarget(4)->identity;
  const auto releaseAttempts = slots.attempts;
  {
    Access::Read held(p);
    auto& playing = Access::stage(p, 4);
    check(p.removeBlock(1), "Could not remove a capacity-bearing sibling");
    check(p.blockCount() == 4 && p.latency_samples() == 4 * delay &&
          slots.attempts == releaseAttempts && slots.live == 4 &&
          Access::stage(p, 3).a2ReserveOnly() && &playing != &Access::stage(p, 3) &&
          playing.latencySamples() == 0 && !playing.a2Prepared() &&
          identity.lock() == p.catalogReplaceTarget(3)->identity.lock(),
          "Retained fifth did not reserve the vacancy independently of the active reader");
  }
  Access::awaitIdle(p);
  check(slots.live == 4 && slots.attempts == releaseAttempts + 1 &&
        Access::stage(p, 3).a2Prepared() && Access::stage(p, 3).a2ProviderActive() &&
        p.latency_samples() == 4 * delay && p.gpuStatus().a2Refusal.empty(),
        "A released lease did not promote the retained fifth exactly once without an editor");
  slots.simulateAll = false;
}

void checkUnavailableVacancy(const Bytes& bytes, bool noRecord) {
  check(!slots.live, "Leaked slot before refused vacancy");
  slots.simulateAll = true;
  Host host(makeObservedProcessor);
  auto& p = static_cast<Processor&>(*host.processor());
  for (int i = 0; i < 5; ++i) p.loadCatalogAsset(bytes, true, true);
  p.setGpuRequested(true);
  host.prepare(48000, 4096, 2, 2);
  // Only the retained fifth gets a fresh table. Its refusal must not
  // prevent the other three prequalified stages from starting.
  slots.noRecord = noRecord;
  slots.refuse128 = !noRecord;
  check(p.removeBlock(0), "Failed to release a slot before the first observation");
  slots.noRecord = slots.refuse128 = false;
  const auto attempts = slots.attempts;
  for (int i = 0; i < 4; ++i) processHostBlock(host, 128);
  p.serviceA2Control();
  if (noRecord) Access::awaitIdle(p);
  check(slots.live == 3 && slots.attempts == attempts + 3 &&
        Access::stage(p, 3).latencySamples() == (noRecord ? 0 : delay) &&
        p.gpuStatus().a2Refusal == (noRecord ? "no_record" : "deadline_too_tight"),
        "An unavailable vacancy hid its refusal or blocked its eligible siblings");
  slots.simulateAll = false;
}

// A failed promotion still owns its delayed CPU position. A new fifth
// provider must not consume that position while the user edits the tier.
void checkObservedFailedFifth(const Bytes& bytes) {
  check(!slots.live, "Leaked slot before failed promotion case");
  slots.simulateAll = true;
  slots.failStart = true;
  slots.beforeFailedStart = [] { slots.failStart = false; };
  Host host(makeObservedProcessor);
  auto& p = static_cast<Processor&>(*host.processor());
  for (int i = 0; i < 5; ++i) p.loadCatalogAsset(bytes, true, true);
  p.setGpuRequested(true);
  const auto attempts = slots.attempts;
  host.prepare(48000, 4096, 2, 2);
  check(p.latency_samples() == 4 * delay && !Access::stage(p, 4).latencySamples(),
        "A fifth reserve entered the initial observed delay map");
  for (int i = 0; i < 4; ++i) processHostBlock(host, 64);
  Access::awaitIdle(p);
  slots.beforeFailedStart = {};
  check(slots.attempts == attempts + 4 && slots.live == 3 &&
        Access::stage(p, 0).a2ReserveOnly() &&
        Access::retryFailure(p, 0) == "provider_unavailable" &&
        Access::stage(p, 4).a2PreparationReason() == "stream_capacity" &&
        !Access::stage(p, 4).latencySamples() && p.latency_samples() == 4 * delay,
        "Fifth model took the failed provider's delayed position");
  for (int i = 0; i < 2 * delay / 64; ++i) processHostBlock(host, 64);
  check(Access::stage(p, 0).startupPadding() == 0, "Refused reserve did not become audible");
  const auto change = [&](int i) {
    const auto target = p.catalogReplaceTarget(i).value();
    check(p.setBlockTier(target, p.restoreGeneration(), true), "Tier edit refused");
  };
  change(4);
  check(slots.attempts == attempts + 4 && !Access::stage(p, 4).latencySamples() &&
        Access::stage(p, 0).a2ReserveOnly() && p.latency_samples() == 4 * delay,
        "Fifth tier change stole an occupied reserve");
  change(0);
  Access::awaitIdle(p);
  check(slots.live == 4 && slots.attempts == attempts + 5 &&
        Access::stage(p, 0).a2Prepared() && Access::stage(p, 0).startupPadding() == 0 &&
        !Access::stage(p, 4).latencySamples() && p.latency_samples() == 4 * delay,
        "Retry of a playing reserve changed latency, capacity or history");
  slots.simulateAll = false;
}

void checkObservedHistoryReservationAccounting(const Bytes& bytes, const std::filesystem::path& preset) {
  check(!slots.live, "Leaked slot before history-reservation case");
  slots.failStart = false;
  slots.noRecord = false;
  slots.refuse128 = false;
  slots.simulateNext = false;
  slots.simulateAll = true;
  Host host(makeObservedProcessor);
  auto& p = static_cast<Processor&>(*host.processor());
  // Restore distinct models at every position. No sibling can be copied
  // unchanged and the original history entry predates delay accounting.
  for (int i = 0; i < 5; ++i) p.loadCatalogAsset(bytes, true, true);
  p.setGpuRequested(true);
  Host author(makeObservedProcessor);
  auto& source = static_cast<Processor&>(*author.processor());
  for (int i = 0; i < 5; ++i)
    source.loadCatalogAsset(t3k::fixtures::a2SignalBytes(0.30f + 0.05f * i), true, true);
  auto first = source.blockSettings(0).value();
  first.enabled = false;
  check(source.setBlockSettings(0, first), "Could not author the bypassed history snapshot");
  source.setGpuRequested(true);
  check(!std::filesystem::exists(preset), "Provide a fresh history preset path");
  source.savePreset(preset);
  p.loadPreset(preset);
  std::filesystem::remove(preset);
  host.prepare(48000, 4096, 2, 2);
  check(p.latency_samples() == 4 * delay && !Access::stage(p, 0).latencySamples(),
        "History fixture did not prepare four positional delay reservations");
  // Undo before any callback. The delayed CPU reservations must hold
  // their positions even though no provider lease exists yet.
  check(!slots.live && p.undoChain(), "History reservation undo refused");
  check(!Access::stage(p, 0).latencySamples() && p.latency_samples() == 4 * delay,
        "History undo let the newly enabled first model displace a later reserved position");
  for (int i = 0; i < 4; ++i) processHostBlock(host, 64);
  Access::awaitIdle(p);
  check(slots.live == 4 && !Access::stage(p, 0).a2Prepared(),
        "History undo switched the occupied positions during promotion");
  for (std::size_t i = 1; i < 5; ++i)
    check(Access::stage(p, i).a2Prepared() && Access::stage(p, i).a2ProviderActive(),
          "History undo lost an inherited delayed sibling");
  check(p.redoChain() && p.undoChain() && p.latency_samples() == 4 * delay &&
        !Access::stage(p, 0).latencySamples(), "Explicit delay map changed on redo");
  slots.simulateAll = false;
}

void checkRetainedCpuHistory(const Bytes& bytes) {
  check(!slots.live, "Leaked slot before history of a retained CPU block");
  Host host(makeObservedProcessor);
  auto& p = static_cast<Processor&>(*host.processor());
  for (int i = 0; i < 5; ++i) p.loadCatalogAsset(bytes, true, true);
  auto first = p.blockSettings(0).value();
  first.enabled = false;
  check(p.setBlockSettings(0, first), "Cannot bypass first stage");
  first.enabled = true;
  check(p.setBlockSettings(0, first), "Cannot restore first stage");
  p.setGpuRequested(true);
  host.prepare(48000, 4096, 2, 2);
  check(!Access::stage(p, 4).latencySamples() && p.latency_samples() == 4 * delay,
        "Expected a fifth CPU stage before undo");
  // The fifth model is unchanged. Undo makes room for it, but assigning
  // a reservation without preparing a new DSP instance loses a delay.
  Access::Read held(p);
  auto& original = Access::stage(p, 4);
  check(p.undoChain() && !p.blockSettings(0)->enabled &&
        Access::stage(p, 4).latencySamples() == delay && p.latency_samples() == 4 * delay,
        "Undo retained a zero-delay CPU stage in a reserved position");
  check(!original.latencySamples() && &original != &Access::stage(p, 4),
        "Undo mutated the DSP of the playing rig");
}

void checkSmallerCpuHistory(const Bytes& bytes) {
  check(!slots.live, "Leaked slot before shrinking the restored chain");
  Host host(makeObservedProcessor);
  auto& p = static_cast<Processor&>(*host.processor());
  for (int i = 0; i < 6; ++i) p.loadCatalogAsset(bytes, true, true);
  check(p.moveBlock(5, 0), "Cannot move the sixth model ahead of its siblings");
  p.setGpuRequested(true);
  host.prepare(48000, 4096, 2, 2);
  check(p.undoChain() && p.blockCount() == 6 && p.latency_samples() == 4 * delay &&
        Access::stage(p, 5).latencySamples() == delay && !Access::stage(p, 3).latencySamples(),
        "Undo failed to preserve the moved owner's delay");
  Access::Read held(p);
  auto& original = Access::stage(p, 3);
  check(p.undoChain() && p.blockCount() == 5 && p.latency_samples() == 4 * delay &&
        Access::stage(p, 3).latencySamples() == delay && !Access::stage(p, 4).latencySamples(),
        "Removing the sixth owner failed to prepare the newly reserved fourth model");
  check(!original.latencySamples() && &original != &Access::stage(p, 3),
        "Shrinking history modified the playing DSP");
}

void checkObservedUndoFifth(const Bytes& bytes) {
  check(!slots.live, "Leaked slot before observed undo");
  Host host(makeObservedProcessor);
  auto& p = static_cast<Processor&>(*host.processor());
  for (int i = 0; i < 5; ++i) p.loadCatalogAsset(bytes, true, true);
  check(p.removeBlock(0), "Could not remove first block before preparation");
  p.setGpuRequested(true);
  host.prepare(48000, 4096, 2, 2);
  check(p.latency_samples() == 4 * delay && p.undoChain() && p.blockCount() == 5,
        "Could not restore a pre-prepare five-block snapshot");
  check(!Access::stage(p, 0).latencySamples() && p.latency_samples() == 4 * delay,
        "Undo took a delay from one of the four retained siblings");
  for (int i = 1; i < 5; ++i)
    check(Access::stage(p, i).latencySamples() == delay, "Undo displaced a delayed sibling");
  for (int i = 0; i < 4; ++i) processHostBlock(host, 64);
  Access::awaitIdle(p);
  check(slots.live == 4 && p.latency_samples() == 4 * delay &&
        !Access::stage(p, 0).a2Prepared(), "Undo overcommitted the observed shape");
  check(p.redoChain() && p.undoChain() && p.latency_samples() == 4 * delay &&
        !Access::stage(p, 0).latencySamples(), "The restored delay map did not survive redo");
}

void checkObservedReenableFifth(const Bytes& bytes, const std::filesystem::path& preset, bool guarded) {
  check(!slots.live, "Leaked slot before observed re-enable");
  slots.simulateAll = true;
  slots.failStart = true;
  slots.beforeFailedStart = [] { slots.failStart = false; };
  Host host(makeObservedProcessor);
  auto& p = static_cast<Processor&>(*host.processor());
  for (int i = 0; i < 5; ++i) p.loadCatalogAsset(bytes, true, true);
  p.setGpuRequested(true);
  host.prepare(48000, 4096, 2, 2);
  for (int i = 0; i < 4; ++i) processHostBlock(host, 64);
  Access::awaitIdle(p);
  slots.beforeFailedStart = {};
  check(Access::retryFailure(p, 0) == "provider_unavailable" && slots.live == 3,
        "Failed to establish the playing CPU reserve");
  for (int i = 0; i < 2 * delay / 64; ++i) processHostBlock(host, 64);
  auto fourth = p.blockSettings(3).value();
  fourth.enabled = false;
  const auto attemptsBeforeBypass = slots.attempts;
  check(p.setBlockSettings(3, fourth) && p.latency_samples() == 4 * delay &&
        Access::stage(p, 4).a2ProviderActive() && slots.attempts == attemptsBeforeBypass + 1 &&
        !Access::stage(p, 3).a2Prepared() && Access::stage(p, 0).startupPadding() == 0,
        "Bypass did not transfer the vacancy to the retained fifth");
  check(p.setBlockTier(p.catalogReplaceTarget(4).value(), p.restoreGeneration(), true) &&
        Access::stage(p, 4).a2Prepared() && p.latency_samples() == 4 * delay &&
        Access::stage(p, 0).startupPadding() == 0, "Fifth did not take the free slot");
  fourth.enabled = true;
  if (guarded) {
    Access::protection(p).dropouts.store(1);
    const auto attempts = slots.attempts;
    check(p.setBlockSettings(3, fourth) && slots.attempts == attempts &&
          p.latency_samples() == 4 * delay && !Access::stage(p, 3).latencySamples(),
          "Protection restored a fifth delay from a stale bypass flag");
  } else {
    Host author(makeObservedProcessor);
    auto& source = static_cast<Processor&>(*author.processor());
    check(source.deserialize_plugin_state(p.serialize_plugin_state()) &&
          source.setBlockSettings(3, fourth) &&
          source.setBlockTier(source.catalogReplaceTarget(0).value(), source.restoreGeneration(), true),
          "Could not author the five-block preset");
    check(!std::filesystem::exists(preset), "Provide a fresh preset path");
    source.savePreset(preset);
    p.loadPreset(preset);
    std::filesystem::remove(preset);
    Access::awaitIdle(p);
    check(p.latency_samples() == 4 * delay && Access::stage(p, 0).latencySamples() == delay &&
          Access::stage(p, 0).startupPadding() == 0 && p.blockTierOptions(0)->high() &&
          !Access::stage(p, 3).latencySamples() && Access::stage(p, 4).a2Prepared(),
          "Preset displaced a playing reserve in favor of a remembered bypass");
  }
  slots.simulateAll = false;
}

void checkObservedRefusedPreset(const Bytes& bytes, const std::filesystem::path& preset) {
  check(!slots.live, "Leaked slot before refused-preset case");
  slots.noRecord = false;
  slots.refuse128 = false;
  slots.simulateAll = false;
  slots.simulateNext = false;
  Host host(makeObservedProcessor);
  auto& p = static_cast<Processor&>(*host.processor());
  p.loadCatalogAsset(bytes, true, false);
  p.setGpuRequested(true);
  host.prepare(48000, 4096, 2, 2);
  check(!std::filesystem::exists(preset), "Supply a new path for the refused preset fixture");
  p.savePreset(preset);
  int position = 0;
  slots.failStart = true;
  for (int i = 0; i < 4; ++i) {
    processHostBlock(host, 64, false, false, position);
    position += 64;
  }
  Access::awaitIdle(p);
  slots.failStart = false;
  auto& refused = Access::stage(p, 0);
  check(slots.live == 0 && refused.latencySamples() == delay && !refused.a2Prepared() &&
        p.latency_samples() == delay && p.gpuStatus().a2Refusal == "provider_unavailable" &&
        !Access::observing(p),
        "Failed observed promotion lost its delayed reserve or refusal");
  for (int i = 0; i < 10; ++i) {
    processHostBlock(host, 64, false, false, position);
    position += 64;
  }
  const auto attempts = slots.attempts, starts = slots.starts;
  const auto identity = p.catalogReplaceTarget(0)->identity;
  p.loadPreset(preset);
  std::filesystem::remove(preset);
  auto& retained = Access::stage(p, 0);
  check(!identity.expired() && identity.lock() == p.catalogReplaceTarget(0)->identity.lock() &&
        slots.attempts == attempts && slots.starts == starts && !slots.live &&
        !retained.a2Prepared() && retained.startupPadding() == 0 &&
        p.gpuStatus().a2Refusal == "provider_unavailable" && p.latency_samples() == delay,
        "Identical preset restarted a playing reserve or lost its refusal");
  processHostBlock(host, 64, false, false, position);
}

void checkObservedIneligible(const Bytes& bytes) {
  check(!slots.live, "Leaked slot before ineligible case");
  slots.failStart = false;
  slots.noRecord = false;
  slots.simulateNext = false;
  slots.simulateAll = false;
  slots.refuse128 = true;
  const auto starts = slots.starts;
  Host host(makeObservedProcessor);
  auto& p = static_cast<Processor&>(*host.processor());
  p.loadCatalogAsset(bytes, true, false);
  host.prepare(48000, 4096, 2, 2);
  p.setGpuRequested(true); // Restore the saved GPU preference after host preparation.
  check(p.latency_samples() == delay && p.gpuStatus().a2Refusal == "waiting_host_shape" &&
        Access::cells(p, 0).cells[1].eligible &&
        Access::cells(p, 0).cells[2].reason == "deadline_too_tight" &&
        !Access::cells(p, 0).cells[2].eligible,
        "Observed preparation did not retain the eligible and refused cells");
  int position = 0;
  {
    auto held = Access::holdControl(p);
    for (int i = 0; i < 4; ++i) {
      processHostBlock(host, 128, false, false, position);
      position += 128;
    }
  }
  check(t3k::a2::ObservedBlock::frames(Access::observation(p)) == 128 &&
        !p.serviceA2Control() && slots.starts == starts &&
        p.gpuStatus().a2Refusal == "deadline_too_tight" && Access::observing(p),
        "Confirmed shape did not surface its refusal while observing");
  slots.simulateNext = true;
  for (int i = 0; i < 4; ++i) {
    processHostBlock(host, 64, false, false, position);
    position += 64;
  }
  Access::awaitIdle(p);
  check(t3k::a2::ObservedBlock::frames(Access::observation(p)) == 64 && slots.starts == starts + 1 &&
        slots.live == 1 && Access::stage(p, 0).a2Prepared() &&
        Access::stage(p, 0).a2ProviderActive() && p.gpuStatus().a2Refusal.empty(),
        "Observation did not retain and later promote an eligible shape");
  slots.refuse128 = false;
  slots.simulateNext = false;
}

void checkObservedRefusalRow(const Bytes& bytes) {
  check(!slots.live, "Leaked slot before refusal-row case");
  slots.failStart = false;
  slots.noRecord = true;
  slots.refuse128 = true;
  slots.simulateNext = false;
  slots.simulateAll = false;
  Host host(makeObservedProcessor);
  auto& p = static_cast<Processor&>(*host.processor());
  p.loadCatalogAsset(bytes, true, false);
  host.prepare(48000, 4096, 2, 2);
  p.setGpuRequested(true);
  check(p.gpuStatus().a2Refusal == "waiting_host_shape",
        "Unconfirmed all-refused cells exposed the last probed reason");
  int position = 0;
  for (int i = 0; i < 4; ++i) {
    processHostBlock(host, 64, false, false, position);
    position += 64;
  }
  Access::awaitIdle(p);
  check(t3k::a2::ObservedBlock::frames(Access::observation(p)) == 64 &&
        p.gpuStatus().a2Refusal == "no_record" && !slots.live,
        "Confirmed callback size did not select its refusal row");
  slots.noRecord = false;
  slots.refuse128 = false;
}

void checkObservedRefusedThenChanges(const Bytes& bytes) {
  check(!slots.live, "Leaked slot before refused-change case");
  slots.failStart = false;
  slots.noRecord = false;
  slots.refuse128 = true;
  slots.simulateNext = true;
  slots.simulateAll = false;
  Host host(makeObservedProcessor);
  auto& p = static_cast<Processor&>(*host.processor());
  p.loadCatalogAsset(bytes, true, false);
  host.prepare(48000, 4096, 2, 2);
  int position = 0;
  for (int i = 0; i < 4; ++i) {
    processHostBlock(host, 128, false, false, position);
    position += 128;
  }
  check(t3k::a2::ObservedBlock::frames(Access::observation(p)) == 128,
        "Could not confirm the refused callback size before GPU opt-in");
  p.setGpuRequested(true);
  check(p.gpuStatus().a2Refusal == "deadline_too_tight" &&
        Access::stage(p, 0).a2ReserveOnly(),
        "Confirmed refusal did not retain a delayed CPU reserve");
  for (int i = 0; i < 4; ++i) {
    processHostBlock(host, 64, false, false, position);
    position += 64;
  }
  Access::awaitIdle(p);
  check(t3k::a2::ObservedBlock::frames(Access::observation(p)) == 64 &&
        Access::stage(p, 0).a2Prepared() && Access::stage(p, 0).a2ProviderActive(),
        "Eligible callback-size change did not promote the retained reserve");
  slots.refuse128 = false;
}

void checkObservedPreset(const Bytes& bytes, const std::filesystem::path& preset) {
  Host host(makeObservedProcessor);
  auto& p = static_cast<Processor&>(*host.processor());
  p.loadCatalogAsset(bytes, true, false);
  p.setGpuRequested(true);
  host.prepare(48000, 4096, 2, 2);
  check(!std::filesystem::exists(preset), "Supply a new path for the observed preset");
  p.savePreset(preset);
  const auto saved = p.serialize_plugin_state();
  const auto root = t3k::fixtures::Json::parse(bytes);
  auto reference = nam::get_dsp(root.at("config").at("submodels").at(0).at("model"));
  reference->ResetAndPrewarm(48000, t3k::GpuNam::blockSize);
  std::array<NAM_SAMPLE, delay> ring{};
  std::array<NAM_SAMPLE, 64> due{}, expected{};
  NAM_SAMPLE* input[]{due.data()};
  NAM_SAMPLE* output[]{expected.data()};
  int position = 0;
  bool heard = false;
  const auto render = [&] {
    processHostBlock(host, 64, false, false, position);
    auto& stage = Access::stage(p, 0);
    for (int i = 0; i < 64; ++i)
      due[i] = std::exchange(ring[(position + i) % delay], stage.input()[i]);
    if (position >= delay) reference->process(input, output, 64);
    for (int i = 0; i < 64; ++i) {
      check(std::abs(Access::output(stage)[i] - expected[i]) < 1e-6,
            "Observed promotion or preset interrupted delayed audio");
      heard |= std::abs(expected[i]) > 1e-6;
    }
    position += 64;
  };
  {
    auto held = Access::holdControl(p);
    // Enter promotion on a half-quantum, after the reserve is audible.
    for (int i = 0; i < 17; ++i) render();
    slots.simulateNext = true;
    // The playing reserve keeps advancing during a slow provider start.
    slots.duringStart = [&] { for (int i = 0; i < 6; ++i) render(); };
  }
  Access::awaitIdle(p);
  check(position == 23 * 64, "The reserve did not render throughout provider preparation");
  for (int i = 0; i < 120; ++i) render();
  check(heard && Access::submitted(Access::stage(p, 0)) == 60 && Access::liveEngine(Access::stage(p, 0)),
        "Slow promotion never delivered audio");
  const auto starts = slots.starts;
  const auto identity = p.catalogReplaceTarget(0)->identity;
  p.loadPreset(preset);
  std::filesystem::remove(preset);
  render();
  check(p.serialize_plugin_state() == saved && !identity.expired() && slots.starts == starts &&
        Access::submitted(Access::stage(p, 0)) == 61 && Access::stage(p, 0).a2ProviderActive() &&
        p.gpuStatus().a2Refusal.empty() && p.latency_samples() == delay,
        "Identical preset stopped or replaced a matching observed stream");
}

Processor& observedFour(Host& host, const Bytes& bytes) {
  auto& p = static_cast<Processor&>(*host.processor());
  check(!slots.live, "A previous instance still owns slots");
  for (int i = 0; i < 4; ++i) p.loadCatalogAsset(bytes, true, true);
  p.setGpuRequested(true);
  host.prepare(48000, 4096, 2, 2);
  for (int i = 0; i < 4; ++i) processHostBlock(host, 64);
  Access::awaitIdle(p);
  check(slots.live == 4 && p.latency_samples() == 4 * delay && p.gpuStatus().a2Refusal.empty(),
        "Four observed streams did not promote");
  return p;
}

void checkObservedRelease(const Bytes& bytes) {
  Host first(makeObservedProcessor), second(makeObservedProcessor);
  auto& p = observedFour(first, bytes);
  const auto state = p.serialize_plugin_state();
  p.release();
  check(!slots.live && slots.starts == slots.stops && !Access::observing(p) &&
        p.serialize_plugin_state() == state && p.blockTierOptions(3)->low(),
        "Release retained provider slots or lost the rig");
  auto& other = observedFour(second, bytes);
  {
    Access::Read held(other);
    tier(other, true);
    check(slots.live == 4 && !Access::stage(other, 3).a2Prepared(),
          "Expected three active and one retired provider");
  }
  other.release();
  check(!slots.live && slots.stops == slots.starts && other.blockTierOptions(3)->high(),
        "Retired or active provider survived release");
  first.prepare(48000, 4096, 2, 2);
  check(!slots.live && p.gpuStatus().a2Refusal == "waiting_host_shape",
        "Reactivation inherited an old observation");
  for (int i = 0; i < 4; ++i) processHostBlock(first, 32);
  Access::awaitIdle(p);
  check(slots.live == 4 && p.serialize_plugin_state() == state, "Released rig did not reprepare");
}

void checkObservedRetry(const Bytes& bytes, bool changeShape) {
  Host host(makeObservedProcessor);
  auto& p = observedFour(host, bytes);
  // Clear the upstream startup padding before replacing the last stage.
  for (int i = 0; i < 36; ++i) processHostBlock(host, 64);
  const auto starts = slots.starts, stops = slots.stops, attempts = slots.attempts;
  {
    Access::Read held(p);
    tier(p, true);
    check(Access::observing(p) && slots.live == 4 && slots.attempts == attempts + 1 &&
          Access::stage(p, 3).a2PreparationReason() == "stream_capacity",
          "Reader timeout did not schedule capacity reclamation");
    for (int i = 0; i < 9; ++i) processHostBlock(host, 64);
    slots.simulateNext = true;
    if (changeShape) slots.duringStart = [&] {
      // Return to the same frame count with a new generation while the
      // unpublished retry owns the fourth lease.
      processHostBlock(host, 32);
      for (int i = 0; i < 4; ++i) processHostBlock(host, 64);
      slots.simulateNext = true;
    };
  }
  Access::awaitIdle(p);
  const unsigned replacements = changeShape ? 2 : 1;
  check(slots.starts == starts + replacements && slots.stops == stops + replacements &&
        slots.attempts == attempts + 1 + replacements && slots.live == 4 &&
        Access::stage(p, 3).a2Prepared() && p.blockTierOptions(3)->high() &&
        p.latency_samples() == 4 * delay, "No-editor retry lost capacity, generation, tier or latency");
  checkMatchingCallbacks(host, 64, 3);
}

void checkObservedOptInRace(const Bytes& bytes) {
  Host host(makeObservedProcessor);
  auto& p = static_cast<Processor&>(*host.processor());
  p.loadCatalogAsset(bytes, true, false);
  host.prepare(48000, 4096, 2, 2);
  for (int i = 0; i < 4; ++i) processHostBlock(host, 64);
  const auto starts = slots.starts, stops = slots.stops;
  slots.duringStart = [&] { processHostBlock(host, 256); };
  p.setGpuRequested(true);
  check(slots.starts == starts + 1 && slots.stops == stops + 1 && !slots.live &&
        p.gpuStatus().a2Refusal == "waiting_host_shape" && p.latency_samples() == delay,
        "Explicit opt-in published a stale provider");
  slots.simulateNext = true;
  for (int i = 0; i < 4; ++i) processHostBlock(host, 32);
  Access::awaitIdle(p);
  check(slots.starts == starts + 2 && slots.live == 1, "New shape was not reconsidered");
  checkMatchingCallbacks(host, 32);
  auto& stage = Access::stage(p, 0);
  const auto submitted = Access::submitted(stage);
  const auto token = Access::observation(p);
  processHostBlock(host, 32, false, true);
  for (int i = 0; i < 3; ++i) processHostBlock(host, 32);
  check(token && Access::observation(p) == token && Access::submitted(stage) == submitted + 1 &&
        p.gpuStatus().a2Refusal.empty() && slots.starts == starts + 2,
        "A same-size transport reset disturbed the confirmed delivery generation");
  // A genuinely replaced token must still suppress the old provider, even
  // if the new generation happens to have the same callback size.
  Access::replaceObservation(p, 32);
  for (int i = 0; i < 4; ++i) processHostBlock(host, 32);
  check(p.gpuStatus().a2Refusal == "delivery_stopped" &&
        Access::shadowContinuedWithoutGpu(stage, submitted + 1),
        "A changed generation with the same size kept the previous provider");
}

void checkObservedIdle(const Bytes& bytes) {
  t3k::a2::ObservationBackoff idle;
  for (const int ms : {15, 30, 60, 120, 240, 480, 960, 960, 960})
    check(idle.next() == std::chrono::milliseconds(ms), "Idle observation did not back off to its cap");
  for (bool unsupported : {false, true}) {
    Host host(makeObservedProcessor);
    auto& p = static_cast<Processor&>(*host.processor());
    p.loadCatalogAsset(bytes, true, false);
    p.setGpuRequested(true);
    const auto attempts = slots.attempts;
    host.prepare(48000, 4096, 2, 2);
    if (unsupported)
      for (int i = 0; i < 12; ++i) processHostBlock(host, 256);
    check(Access::observing(p) && p.gpuStatus().a2Refusal == "waiting_host_shape" &&
          slots.attempts == attempts && !slots.live, "Unconfirmed host started a provider");
    Access::protection(p).dropouts.store(1);
    Access::awaitIdle(p);
    for (int i = 0; i < 4; ++i) processHostBlock(host, 64);
    check(!Access::observing(p) && !p.serviceA2Control() && p.gpuStatus().dropoutBlocks == 1 &&
          slots.attempts == attempts && p.latency_samples() == delay,
          "Dropout guard allowed observation to restart");
  }
}

void startObservedForResume(Host& host, const Bytes& bytes, bool pauseCapture = false,
                            bool synthesizeCaptureReady = true, bool waitAfterDelivery = true) {
  auto& p = static_cast<Processor&>(*host.processor());
  const auto initial = slots.live;
  p.loadCatalogAsset(bytes, true, false);
  p.setGpuRequested(true);
  host.prepare(48000, 128, 2, 2);
  if (pauseCapture) Access::suspendCaptureWorker(p, true);
  slots.simulateNext = true;
  for (int i = 0; i < 4; ++i) processHostBlock(host, 64);
  Access::awaitIdle(p);
  checkMatchingCallbacks(host, 64);
  processHostBlock(host, 64); // Preserve half a quantum across the swap.
  check(slots.live == initial + 1 && Access::stage(p, 0).a2ProviderActive() &&
        Access::observation(p) && p.latency_samples() == delay, "Missing confirmed A2 stage");
  // The headless provider does not emit SDK GPU delivery. Supply a clearly
  // synthetic positive callback observation solely for export plumbing tests.
  if (synthesizeCaptureReady && Access::captureWorkerRunning(p)) {
    const bool faultPending = Access::pendingCaptureExportFault(p) != 0;
    Access::observeCaptureDeliveryForTest(p, {.gpuBlocks = 1, .live = true});
    if (!pauseCapture && waitAfterDelivery) {
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
      while (!Access::captureArmed(p) &&
             !(faultPending && Access::pendingCaptureExportFault(p) == 0) &&
             std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      check(Access::captureArmed(p) ||
            (faultPending && Access::pendingCaptureExportFault(p) == 0),
            "opt-in worker did not acknowledge synthetic readiness");
    }
  }
}

void checkA2CaptureExport(const Processor::A2Capture& capture) {
  constexpr std::int64_t instance = 9'007'199'254'740'993LL;
  const auto raw = t3k::exportA2Capture(capture, 37, instance);
  const auto text = t3k::exportA2CaptureText(capture, 37, instance);
  check(bool(text), "Streaming worker refused a valid capture");
  const auto streamed = nlohmann::json::parse(*text);
  check(streamed == raw,
        "Streaming worker export changed the raw field set");
  for (int phase : {1, 2, 3}) {
    if (phase == 2 && capture.timing->count == 0) continue;
    const auto fail = [](int checkpoint, void* context) {
      if (checkpoint == *static_cast<int*>(context)) throw std::bad_alloc();
    };
    bool caught = false;
    try {
      const auto discarded = t3k::exportA2CaptureText(capture, 37, instance, fail, &phase);
      (void)discarded;
    } catch (const std::bad_alloc&) { caught = true; }
    check(caught, "Allocation failure escaped streaming capture cleanup");
  }
  const auto& window = *capture.timing;
  // Check the entire field set. Even a full trace supplies no schedule, audio or verdict.
  check(raw.size() == 20 && raw.at("schema") == "tone3000.raw-a2-capture.v1" &&
        raw.at("clock_domain") == "cxx_steady_clock_ns" && raw.at("schedule_valid") == false &&
        raw.at("process_id") == 37 && raw.at("instance_id").is_number_integer() &&
        raw.at("instance_id") == instance && raw.at("rig_generation") == capture.rigGeneration &&
        raw.at("single_rig") == capture.singleRig && raw.at("selected_child_index") == capture.child &&
        raw.at("model_id") == capture.modelId && raw.at("model_sha256") == capture.modelSha256 &&
        raw.at("calibration_id") == "" && raw.at("worker_mode") == "none" &&
        raw.at("added_latency_samples") == capture.addedLatency &&
        raw.at("reported_pdc_samples") == capture.reportedLatency && raw.at("earliest_ns") == window.earliestNs &&
        raw.at("sample_rate") == window.rate && raw.at("block_size") == window.frames &&
        raw.at("target_count") == window.target && raw.at("callback_count") == window.count &&
        raw.at("callbacks").is_array() && raw.at("callbacks").size() == window.count,
        "Raw export changed the window, identity or simulated qualification");
  const auto matches = [](const nlohmann::json& value, const t3k::a2::CallbackWindow::Delivery& d) {
    return value.size() == 6 && value.at("gpu_blocks") == d.gpuBlocks &&
           value.at("fallback_blocks") == d.fallbackBlocks && value.at("dropouts") == d.dropouts &&
           value.at("protected_cpu_blocks") == d.protectedCpuBlocks &&
           value.at("live") == d.live && value.at("protected_audio") == d.protectedAudio;
  };
  for (std::size_t i = 0; i < window.count; ++i) {
    const auto& row = window.blocks[i];
    const auto& value = raw.at("callbacks").at(i);
    check(std::isfinite(row.sampleRate) ?
              streamed.at("callbacks").at(i).at("sample_rate").is_number_float() :
              streamed.at("callbacks").at(i).at("sample_rate").is_null(),
          "Streaming export changed the observed rate type");
    check(value.size() == 21 && value.at("monotonic_start_ns").is_number_integer() &&
          value.at("monotonic_end_ns").is_number_integer() && value.at("monotonic_start_ns") == row.startNs &&
          value.at("monotonic_end_ns") == row.endNs && value.at("local_callback_index") == i &&
          value.at("outer_cycle_ns") == row.cycleNs && value.at("start_mach_ticks") == row.startTicks &&
          value.at("end_mach_ticks") == row.endTicks &&
          value.at("host_time_ns").is_number_integer() && value.at("host_time_ns") == row.hostTimeNs &&
          value.at("host_time_valid") == row.hostTimeValid &&
          value.at("position_samples").is_number_integer() &&
          !value.at("position_samples").is_number_unsigned() &&
          value.at("position_samples") == row.position && value.at("position_valid") == row.positionValid &&
          value.at("steady_sample").is_number_integer() && value.at("steady_sample") == row.steadySample &&
          value.at("steady_sample_valid") == row.steadySampleValid &&
          value.at("timing_discontinuity") == row.timingDiscontinuity &&
          value.at("rig_generation") == row.rigGeneration &&
          value.at("sample_rate") == row.sampleRate && value.at("frames") == row.frames &&
          value.at("sample_rate_bits") == std::bit_cast<std::uint64_t>(row.sampleRate) &&
          value.at("realtime") == row.realtime && value.at("discontinuity") == row.discontinuity &&
          matches(value.at("before"), row.before) && matches(value.at("after"), row.after),
          "Raw export lost a callback observation or added derived evidence");
  }
}

void checkA2CaptureActivation(const Bytes& bytes) {
  for (bool release : {false, true}) {
    Host host(makeObservedProcessor);
    auto& p = static_cast<Processor&>(*host.processor());
    startObservedForResume(host, bytes);
    check(p.armA2Capture(1), "Could not arm before host reconfiguration");
    processHostBlock(host, 64);
    if (release) {
      p.release();
      check(!p.takeA2Capture(true), "Capture survived host release");
    }
    host.prepare(48000, 128, 2, 2);
    check(!p.takeA2Capture(true), "Capture survived host preparation");
    slots.simulateNext = true;
    for (int i = 0; i < 4; ++i) processHostBlock(host, 64);
    Access::awaitIdle(p);
    check(p.armA2Capture(1), "Cannot start a fresh capture after host reconfiguration");
    processHostBlock(host, 64);
    auto fresh = p.takeA2Capture(true);
    check(fresh && fresh->singleRig && fresh->timing->count == 1 &&
          fresh->timing->blocks[0].rigGeneration == fresh->rigGeneration,
          "New activation included a callback from the previous one");
    checkA2CaptureExport(*fresh);
    // A complete trace with constant nonzero protection counters remains
    // diagnostic even when no counter changes within its single callback.
    fresh->timing->target = fresh->timing->count;
    auto& row = fresh->timing->blocks[0];
    row.realtime = true;
    row.discontinuity = false;
    row.before = {.gpuBlocks = 1, .live = true};
    row.after = {.gpuBlocks = 2, .live = true};
    check(t3k::healthyA2CaptureForExport(*fresh), "Healthy complete window classified as diagnostic");
    row.before.protectedCpuBlocks = row.after.protectedCpuBlocks = 1;
    check(!t3k::healthyA2CaptureForExport(*fresh), "Constant protected CPU count classified as healthy");
    row.before.protectedCpuBlocks = row.after.protectedCpuBlocks = 0;
    row.before.fallbackBlocks = row.after.fallbackBlocks = 1;
    check(!t3k::healthyA2CaptureForExport(*fresh), "Constant fallback count classified as healthy");
    row.before.fallbackBlocks = row.after.fallbackBlocks = 0;
    row.before.dropouts = row.after.dropouts = 1;
    check(!t3k::healthyA2CaptureForExport(*fresh), "Constant dropout count classified as healthy");
    check(p.armA2Capture(1), "Could not rearm for an empty window");
    auto empty = p.takeA2Capture(true);
    check(empty && empty->timing && !empty->timing->count && !empty->singleRig, "Lost empty capture");
    checkA2CaptureExport(*empty);
  }
}

void checkA2CaptureOversize(const Bytes& bytes) {
  Host host(makeObservedProcessor);
  auto& p = static_cast<Processor&>(*host.processor());
  startObservedForResume(host, bytes);
  check(p.armA2Capture(1), "Could not arm before oversized callback");
  processHostBlock(host, 256);
  auto failed = p.takeA2Capture(true);
  check(failed && failed->timing->count == 1 && failed->timing->blocks[0].frames == 256 &&
        !failed->timing->blocks[0].realtime && !failed->timing->blocks[0].discontinuity,
        "Oversized callback marked eligible for realtime delivery");
  checkA2CaptureExport(*failed);

  // Corrupt only the detached snapshot, never the running processor.
  check(t3k::exportA2Capture(*failed, 0, 1).is_null() && t3k::exportA2Capture(*failed, 1, 0).is_null() &&
        t3k::exportA2Capture(*failed, -1, 1).is_null() && t3k::exportA2Capture(*failed, 1, -1).is_null(),
        "Accepted an unbound host identity");
  check(!t3k::exportA2CaptureText(*failed, 0, 1) &&
        !t3k::exportA2CaptureText(*failed, 1, 0) &&
        !t3k::exportA2CaptureText(*failed, -1, 1) &&
        !t3k::exportA2CaptureText(*failed, 1, -1),
        "Streaming export accepted an unbound host identity");
  const auto reject = [&](auto& field, auto bad) {
    auto original = std::exchange(field, bad);
    check(t3k::exportA2Capture(*failed, 37, 1).is_null() &&
          !t3k::exportA2CaptureText(*failed, 37, 1),
          "Exported malformed capture controls");
    field = std::move(original);
  };
  reject(failed->timing, nullptr);
  auto& window = *failed->timing;
  reject(window.count, window.target + 1);
  reject(window.count, std::numeric_limits<std::size_t>::max());
  reject(window.target, window.blocks.size() + 1);
  reject(window.target, window.target - 1);
  reject(window.target, 0);
  reject(window.frames, 256);
  reject(window.rate, 0);
  reject(window.earliestNs, 0);
  reject(failed->rigGeneration, 0);
  reject(failed->modelId, "private/model.nam");
  reject(failed->modelSha256, "private");
  reject(failed->calibration, "../Mac16,1-26A100-lite.json");
  reject(failed->worker, static_cast<t3k::A2WorkerMode>(255));

  // An interrupted callback must keep its missing end and distinct failure counters.
  window.blocks[0].endNs = 0;
  window.blocks[0].before.fallbackBlocks = 3;
  window.blocks[0].after.dropouts = 7;
  checkA2CaptureExport(*failed);

  // A bad observation stays in the trace. Exercise nonempty record and fallback encoding here only.
  const bool lite = failed->modelId.starts_with("tone3000-a2-lite-");
  const std::string suffix = lite ? "-lite.json" : "-full.json";
  reject(failed->calibration, lite ? "Mac16,1-26A100-full.json" : "Mac16,1-26A100-lite.json");
  reject(failed->calibration, "Mac16,1-26C" + suffix);
  reject(failed->calibration, std::string(63, 'M') + "1,2-26C91" + suffix);
  reject(failed->calibration, "Mac16,1-26C" + std::string(63, '1') + suffix);
  check(!t3k::a2_calibration_detail::validBuild("26C") &&
        t3k::a2_calibration_detail::validBuild("26C91a"), "Build suffix validation diverged");
  failed->calibration = "Mac16,1-26A100a" + suffix;
  failed->worker = t3k::A2WorkerMode::sdk_fallback;
  {
    int phase = 7;
    const auto fail = [](int checkpoint, void* context) {
      if (checkpoint == *static_cast<int*>(context)) throw std::bad_alloc();
    };
    bool caught = false;
    try {
      const auto discarded = t3k::exportA2CaptureText(*failed, 37, 1, fail, &phase);
      (void)discarded;
    } catch (const std::bad_alloc&) { caught = true; }
    check(caught, "Allocation failure missed calibration identity validation");
  }
  // Use a payload that cannot survive conversion of the integer bits to double.
  for (double rate : {std::bit_cast<double>(std::uint64_t{0x7ff8000000000017ULL}),
                      std::numeric_limits<double>::infinity(),
                      -std::numeric_limits<double>::infinity()}) {
    window.blocks[0].sampleRate = rate;
    const auto encoded = t3k::exportA2Capture(*failed, 37, 1);
    const auto raw = nlohmann::json::parse(encoded.dump());
    const auto streamed = t3k::exportA2CaptureText(*failed, 37, 1);
    check(raw.at("calibration_id") == failed->calibration && raw.at("worker_mode") == "sdk_fallback" &&
          streamed && nlohmann::json::parse(*streamed) == raw &&
          raw.at("callbacks").size() == 1 && raw.at("callbacks").at(0).at("sample_rate").is_null() &&
          raw.at("callbacks").at(0).at("sample_rate_bits").is_number_unsigned() &&
          raw.at("callbacks").at(0).at("sample_rate_bits").get<std::uint64_t>() ==
              std::bit_cast<std::uint64_t>(rate),
          "Lost fallback identity or nonfinite sample-rate representation");
  }
}

// Exercise the actual process() boundaries with the simulated transport.
// Its worker mode and calibration must stay visibly unqualified.
void checkA2Capture(const Bytes& bytes) {
  Host host(makeObservedProcessor);
  auto& p = static_cast<Processor&>(*host.processor());
  check(!p.armA2Capture(1) && !p.takeA2Capture(true), "Captured an empty or unprepared rig");
  startObservedForResume(host, bytes);
  // A prior handoff can leave a nonzero lifetime count after delivery has recovered.
  Access::protection(p).protectedCpuBlocks.store(1);
  check(!p.armA2Capture(0) && p.armA2Capture(1) && !p.armA2Capture(1),
        "Capture did not require one explicit request");
  const auto now = [] {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
  };
  const auto earliest = now();
  for (int i = 0; i < 512; ++i) {
    pulp::format::ProcessContext context{};
    context.sample_rate = 48000;
    context.num_samples = 64;
    context.position_samples = i * 64;
    context.host_time_ns = i % 2 == 0 ? 1'000'000'000LL + i * 64'000'000'000LL / 48000 : 0;
    context.transport_validity.set(pulp::format::TransportField::HostTime, i % 2 == 0);
    context.transport_validity.set(pulp::format::TransportField::SamplePosition, i % 2 == 0);
    context.timing.steady_sample = i * 64;
    context.timing.has_steady_sample = i % 2 == 0;
    context.timing.discontinuity = i == 100;
    processHostContext(host, 64, context, i * 64);
    if (i == 510) check(!p.takeA2Capture(), "Returned an unfinished interval");
  }
  const auto latest = now();
  auto captured = p.takeA2Capture();
  check(captured && captured->singleRig && captured->timing && !p.takeA2Capture(true) && captured->rigGeneration &&
        captured->calibration.empty() && captured->worker == t3k::A2WorkerMode::none &&
        captured->addedLatency == delay && captured->reportedLatency == delay &&
        captured->modelSha256 == pulp::runtime::sha256_hex(bytes.data(), bytes.size()) &&
        captured->child == Access::stage(p, 0).a2Status().tier->index,
        "Wrong capture binding or simulated transport acquired a real approval");
  const auto model = t3k::importA2Model(bytes, p.blockSettings(0)->modelSize);
  check(model && captured->modelId == t3k::a2TierId(*model), "Capture used a different tier identity");
  const auto& window = *captured->timing;
  check(window.count == 512 && window.count == window.target && window.rate == 48000 && window.frames == 64,
        "Wrong host shape in capture");
  auto previous = static_cast<std::uint64_t>(earliest);
  for (std::size_t i = 0; i < window.count; ++i) {
    const auto& row = window.blocks[i];
    check(row.startNs >= previous && row.endNs > row.startNs &&
          row.endNs <= static_cast<std::uint64_t>(latest) &&
          row.rigGeneration == captured->rigGeneration && row.frames == 64 &&
          row.sampleRate == 48000 && row.realtime && row.discontinuity == (i == 100) &&
          row.position == static_cast<std::int64_t>(i * 64) &&
          row.positionValid == (i % 2 == 0) && row.steadySample == static_cast<std::int64_t>(i * 64) &&
          row.steadySampleValid == (i % 2 == 0) && row.timingDiscontinuity == (i == 100) &&
          row.hostTimeValid == (i % 2 == 0) &&
          row.hostTimeNs == (i % 2 == 0 ? 1'000'000'000LL + static_cast<std::int64_t>(i) * 64'000'000'000LL / 48000 : 0) &&
          row.before.protectedCpuBlocks == 1 && row.after.protectedCpuBlocks == 1 &&
          row.before.live && row.after.live && !row.before.protectedAudio && !row.after.protectedAudio,
          "Capture lost host context or borrowed the simulated admission clock");
    previous = row.endNs;
  }
  check(p.armA2Capture(1), "Could not rearm after consuming capture");
  processHostBlock(host, 64);
  processHostBlock(host, 64, false, true);
  pulp::format::ProcessContext jump{};
  jump.num_samples = 64;
  jump.position_samples = -64;
  jump.host_time_ns = 9'007'199'254'740'993LL;
  jump.transport_jump = true;
  processHostContext(host, 64, jump, 0);
  processHostBlock(host, 64, true);
  p.setGpuRequested(false);
  processHostBlock(host, 64);
  auto failed = p.takeA2Capture(true);
  check(failed && !failed->singleRig && failed->timing->count == 5,
        "Capture accepted callbacks from two rigs as one");
  const auto& rows = failed->timing->blocks;
  check(rows[0].before.live && rows[1].realtime && rows[1].discontinuity &&
        rows[2].realtime && rows[2].discontinuity && rows[2].position == -64 &&
        rows[2].hostTimeNs == jump.host_time_ns && !rows[3].realtime && !rows[3].discontinuity &&
        rows[3].after.protectedAudio && rows[4].rigGeneration != failed->rigGeneration &&
        !rows[4].after.live && !p.armA2Capture(1),
        "Transport, offline, protected delivery or rig replacement concealed by capture");
  checkA2CaptureExport(*captured);
  checkA2CaptureExport(*failed);
}

void checkIndependentWindowInterleavings() {
  using Window = t3k::a2::CallbackWindow;
  const auto at = [](std::uint64_t stamp) { return [stamp]() noexcept { return stamp; }; };
  const auto validRow = [](Window::Block& row) {
    row.rigGeneration = 1;
    row.realtime = true;
    row.before.live = row.after.live = true;
    row.before.gpuBlocks = row.after.gpuBlocks = 1;
  };
  // Independent model: the seven events are publication of a replacement,
  // callback entry, callback exit, readiness loss, full-only worker take,
  // partial lifecycle take and a nonlive callback. No cleanup take is used.
  std::array<int, 7> events{0, 1, 2, 3, 4, 5, 6};
  std::size_t orders = 0, healthyNames = 0, failedNames = 0, partialNames = 0;
  do {
    Window window;
    check(window.arm(1, 48000, 128), "reference initial arm failed");
    for (int i = 0; i < 511; ++i) {
      auto seed = window.begin(at(2));
      check(bool(seed), "reference initial row failed");
      validRow(seed.block());
    }
    struct Expected {
      bool active = true, writing = false, complete = false, failed = false, invalidRow = false;
      std::size_t rows = 511;
      std::size_t invalidAt = std::numeric_limits<std::size_t>::max();
    } expected;
    std::unique_ptr<Window::Writer> writer;
    const auto collect = [&](bool includePartial, bool lifecycle) {
      const bool shouldTake = expected.active && !expected.writing &&
          (expected.complete || includePartial);
      const auto rows = expected.rows;
      const auto failed = expected.failed;
      const auto invalid = expected.invalidRow;
      auto snapshot = window.take(includePartial);
      check(bool(snapshot) == shouldTake, "reference model disagreed on collection eligibility");
      if (!snapshot) return;
      if (snapshot->count != rows || snapshot->failed != failed)
        std::cerr << "interleaving order=" << events[0] << events[1] << events[2] << events[3]
                  << events[4] << events[5] << events[6] << " expected rows=" << rows
                  << " failed=" << failed << " actual rows=" << snapshot->count
                  << " failed=" << snapshot->failed << '\n';
      check(snapshot->count == rows && snapshot->failed == failed,
            "reference model disagreed on retained rows or verdict");
      for (std::size_t row = 0; row < rows; ++row)
        check(snapshot->blocks[row].rigGeneration == 1 && snapshot->blocks[row].before.live &&
              snapshot->blocks[row].after.live == (row != expected.invalidAt),
              "reference model disagreed on accepted callback contents");
      t3k::Processor::A2Capture capture;
      capture.rigGeneration = 1;
      capture.singleRig = true;
      capture.exportWindowFailed = snapshot->failed;
      capture.lifecycleDetached = lifecycle;
      capture.timing = std::move(snapshot);
      const bool shouldBeHealthy = rows == 512 && !failed && !invalid && !lifecycle;
      const auto expectedName = rows != 512 ? "raw.partial.json" :
          shouldBeHealthy ? "raw.json" : "raw.failed.json";
      check(t3k::healthyA2CaptureForExport(capture) == shouldBeHealthy &&
            std::string_view(t3k::a2CaptureFilenameForExport(capture)) == expectedName,
            "reference model disagreed on production filename classification");
      if (std::string_view(expectedName) == "raw.json") ++healthyNames;
      else if (std::string_view(expectedName) == "raw.failed.json") ++failedNames;
      else ++partialNames;
      expected = {.active = false, .writing = false, .complete = false,
                  .failed = false, .invalidRow = false, .rows = 0};
    };
    for (const int event : events) {
      switch (event) {
      case 0: {
        const bool shouldArm = !expected.active;
        const bool armed = window.arm(1, 48000, 128);
        check(armed == shouldArm, "reference model disagreed on replacement publication");
        if (armed) expected = {.active = true, .writing = false, .complete = false,
                               .failed = false, .invalidRow = false, .rows = 0};
        break;
      }
      case 1: {
        const bool shouldEnter = expected.active && !expected.writing && !expected.complete;
        auto candidate = std::make_unique<Window::Writer>(window.begin(at(2)));
        check(bool(*candidate) == shouldEnter, "reference model disagreed on callback entry");
        if (shouldEnter) {
          validRow(candidate->block());
          writer = std::move(candidate);
          expected.writing = true;
        }
        break;
      }
      case 2:
        if (expected.writing) {
          writer.reset();
          expected.writing = false;
          expected.complete = ++expected.rows == 512;
        }
        break;
      case 3: // Readiness loss is a verdict transition without a row.
        window.markFailed();
        if (expected.active && !expected.complete) expected.failed = true;
        break;
      case 4: collect(false, false); break;
      case 5: collect(true, true); break;
      case 6: { // Nonlive callback adds a distinct invalid row when it can enter.
        window.markFailed();
        if (expected.active && !expected.complete) expected.failed = true;
        const bool shouldEnter = expected.active && !expected.writing && !expected.complete;
        auto late = window.begin(at(3));
        check(bool(late) == shouldEnter, "reference model disagreed on late nonlive callback");
        if (late) {
          validRow(late.block());
          late.block().after.live = false;
          expected.invalidRow = true;
          expected.invalidAt = expected.rows;
          expected.complete = ++expected.rows == 512;
        }
        break;
      }
      }
      check(window.idle() == !expected.active && window.finished() == expected.complete &&
            window.completedFailed() == (expected.complete && expected.failed),
            "reference model disagreed on the atomic lifecycle or frozen verdict");
    }
    // An unfinished writer is an explicit outstanding obligation. The test
    // records it before scope teardown and does not manufacture completion or
    // collection as an eighth event.
    if (expected.writing) {
      check(!window.take(true), "reference in-flight callback was collected");
      writer.reset(); // Teardown after the modeled sequence and all assertions.
    }
    ++orders;
  } while (std::next_permutation(events.begin(), events.end()));
  check(orders == 5040 && healthyNames == 126 && failedNames == 2352 && partialNames == 1848,
        "reference model did not exercise all orders and export classifications");
  std::cout << "independent A2 window model: " << orders << " orderings, " << healthyNames
            << " healthy, " << failedNames << " failed, " << partialNames << " partial classifications\n";
}

void checkQueuedReprepare(const Bytes& bytes, const std::filesystem::path& base) {
  const auto awaitArmed = [](Processor& processor, const char* detail) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (!Access::captureArmed(processor) && std::chrono::steady_clock::now() < deadline)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    check(Access::captureArmed(processor), detail);
  };
  // Astra: the worker has already checked an empty queue when reprepare
  // detaches a nonempty window. A new live activation cannot acquire a second
  // ticket before the old partial is exported.
  {
    const auto directory = base.string() + "-queued-reprepare";
    std::filesystem::create_directories(directory);
    setenv("TONE3000_A2_CAPTURE_DIR", directory.c_str(), 1);
    Host host(createTone3000Vst3);
    unsetenv("TONE3000_A2_CAPTURE_DIR");
    startObservedForResume(host, bytes, true, false);
    auto& processor = static_cast<Processor&>(*host.processor());
    CaptureControlScope scope{processor};
    Access::observeCaptureDeliveryForTest(processor, {.gpuBlocks = 1, .live = true});
    Access::suspendCaptureWorker(processor, false);
    awaitArmed(processor, "queued reprepare control did not arm");
    Access::captureHealthyDelivery(processor, true);
    Access::captureAfterQueuePause(processor, true);
    const auto pausedBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (!Access::captureAfterQueueReached(processor) && std::chrono::steady_clock::now() < pausedBy)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    const bool paused = Access::captureAfterQueueReached(processor);
    for (int block = 0; block < 40; ++block) processHostBlock(host, 64);
    host.prepare(48000, 128, 2, 2);
    slots.simulateNext = true;
    for (int block = 0; block < 4; ++block) processHostBlock(host, 64);
    Access::awaitIdle(processor);
    Access::observeCaptureDeliveryForTest(processor, {.gpuBlocks = 1, .live = true});
    Access::captureAfterQueuePause(processor, false);
    const auto retiredBy = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (Access::captureWorkerEnabled(processor) && std::chrono::steady_clock::now() < retiredBy)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    std::filesystem::path output;
    for (const auto& entry : std::filesystem::directory_iterator(directory)) {
      const auto candidate = entry.path() / "raw.partial.json";
      if (std::filesystem::is_regular_file(candidate)) output = candidate;
    }
    check(paused && !Access::captureWorkerEnabled(processor) && !Access::captureArmed(processor) &&
          Access::captureWindowIdle(processor) && !output.empty(),
          "queued old capture left a second window armed without a consumer");
    std::ifstream input(output, std::ios::binary);
    const auto raw = nlohmann::json::parse(input);
    check(raw.at("callback_count") == 40, "queued reprepare lost the old partial window");
  }
}

void checkCaptureModeIsolation(const Bytes& bytes, const std::filesystem::path& base) {
  // A retired automatic exporter cannot be reused as a manual export route.
  // The forced mode below probes ticket recovery even if mode exclusion were
  // accidentally bypassed elsewhere.
  {
    const auto directory = base.string() + "-foreign-manual";
    std::filesystem::create_directories(directory);
    setenv("TONE3000_A2_CAPTURE_DIR", directory.c_str(), 1);
    Host host(createTone3000Vst3);
    unsetenv("TONE3000_A2_CAPTURE_DIR");
    startObservedForResume(host, bytes, false, false);
    auto& processor = static_cast<Processor&>(*host.processor());
    CaptureControlScope scope{processor};
    Access::captureArmDeadlineMs(processor, 150);
    const auto consumedBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (!Access::captureWorkerSawDeadline(processor, Access::captureArmDeadline(processor)) &&
           std::chrono::steady_clock::now() < consumedBy)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    check(Access::captureWorkerSawDeadline(processor, Access::captureArmDeadline(processor)),
          "manual-after-retirement worker used its stale deadline");
    const auto retiredBy = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (Access::captureWorkerEnabled(processor) && std::chrono::steady_clock::now() < retiredBy)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    check(!Access::captureWorkerEnabled(processor) && Access::stage(processor, 0).a2ProviderActive(),
          "manual-after-retirement control lacked a prepared A2 rig");
    check(!processor.armA2Capture(1), "manual capture armed after automatic worker retirement");
    Access::forceManualCaptureModeForTest(processor);
    check(processor.armA2Capture(1), "forced foreign manual control did not arm");
    Access::captureHealthyDelivery(processor, true);
    for (int block = 0; block < 512; ++block) processHostBlock(host, 64);
    host.release();
    check(std::filesystem::is_empty(directory),
          "retired automatic exporter serialized a foreign manual ticket");
  }
  {
    const auto directory = base.string() + "-manual-first";
    std::filesystem::create_directories(directory);
    Host host(createTone3000Vst3);
    startObservedForResume(host, bytes, false, false);
    auto& processor = static_cast<Processor&>(*host.processor());
    CaptureControlScope scope{processor};
    check(processor.armA2Capture(1), "manual-first mode control could not arm");
    check(!processor.enableA2CaptureExport(directory, "vst3") &&
          !Access::captureWorkerRunning(processor),
          "automatic export enabled after manual capture selected the instance mode");
  }
}

void checkOwnerPublicationRace(const Bytes& bytes, const std::filesystem::path& base) {
  for (const bool prepare : {false, true}) {
    for (const int rows : {1, 40, 512}) {
      const auto directory = base.string() + (prepare ? "-prepare-" : "-release-") +
                             std::to_string(rows);
      std::filesystem::create_directories(directory);
      setenv("TONE3000_A2_CAPTURE_DIR", directory.c_str(), 1);
      Host host(createTone3000Vst3);
      unsetenv("TONE3000_A2_CAPTURE_DIR");
      startObservedForResume(host, bytes, true, false);
      auto& processor = static_cast<Processor&>(*host.processor());
      CaptureControlScope scope{processor};
      Access::captureHealthyDelivery(processor, true);
      Access::capturePostArmPause(processor, true);
      Access::observeCaptureDeliveryForTest(processor, {.gpuBlocks = 1, .live = true});
      Access::suspendCaptureWorker(processor, false);
      const auto publishedBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
      while (!Access::capturePostArmReached(processor) &&
             std::chrono::steady_clock::now() < publishedBy)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      check(Access::capturePostArmReached(processor), "owner race did not reach post-arm checkpoint");
      const auto ticket = Access::activeWindowTicket(processor);
      const bool ownedAtPublication = ticket && Access::captureOwnedTicket(processor) == ticket;
      if (!ownedAtPublication) Access::capturePostArmPause(processor, false);
      check(ownedAtPublication, "automatic ticket became visible before ownership publication");
      for (int block = 0; block < rows; ++block) processHostBlock(host, 64);
      check(Access::activeWindowTicket(processor) == ticket &&
            Access::completedWindow(processor) == (rows == 512),
            "owner race did not retain the requested callback rows");
      std::exception_ptr lifecycleError;
      std::thread lifecycle([&] {
        try {
          if (prepare) host.prepare(48000, 128, 2, 2);
          else host.release();
        } catch (...) { lifecycleError = std::current_exception(); }
      });
      const auto enteredBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
      while (!Access::captureSuspended(processor) &&
             std::chrono::steady_clock::now() < enteredBy)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      const bool entered = Access::captureSuspended(processor);
      Access::capturePostArmPause(processor, false);
      lifecycle.join();
      if (lifecycleError) std::rethrow_exception(lifecycleError);
      check(entered, "owner race lifecycle did not start before arming completed");
      const auto expectedName = rows == 512 ? "raw.failed.json" : "raw.partial.json";
      std::vector<std::filesystem::path> files;
      const auto writtenBy = std::chrono::steady_clock::now() + std::chrono::seconds(2);
      do {
        files.clear();
        for (const auto& entry : std::filesystem::recursive_directory_iterator(directory))
          if (entry.is_regular_file()) files.push_back(entry.path());
        if (files.size() == 1 && files.front().filename() == expectedName) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      } while (std::chrono::steady_clock::now() < writtenBy);
      check(files.size() == 1 && files.front().filename() == expectedName,
            "owner race lifecycle lost or misclassified its capture file");
      std::ifstream input(files.front(), std::ios::binary);
      const auto raw = nlohmann::json::parse(input);
      check(raw.at("callback_count") == rows && raw.at("callbacks").size() == rows,
            "owner race lifecycle lost callback rows");
    }
  }
}

void checkPublishedCancellationRetires(const Bytes& bytes, const std::filesystem::path& base) {
  // Reprepare clears readiness while arm holds the rig lock after publishing
  // ticket 1. Rolling back its empty window has consumed this worker's one
  // attempt, even though armA2CaptureImpl returns false.
  {
    const auto directory = base.string() + "-published-empty-reprepare";
    std::filesystem::create_directories(directory);
    setenv("TONE3000_A2_CAPTURE_DIR", directory.c_str(), 1);
    Host host(createTone3000Vst3);
    unsetenv("TONE3000_A2_CAPTURE_DIR");
    startObservedForResume(host, bytes, true, false);
    auto& processor = static_cast<Processor&>(*host.processor());
    CaptureControlScope scope{processor};
    Access::capturePostArmPause(processor, true);
    Access::observeCaptureDeliveryForTest(processor, {.gpuBlocks = 1, .live = true});
    Access::suspendCaptureWorker(processor, false);
    const auto publishedBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (!Access::capturePostArmReached(processor) && std::chrono::steady_clock::now() < publishedBy)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const auto firstTicket = Access::activeWindowTicket(processor);
    const bool published = Access::capturePostArmReached(processor) && firstTicket != 0 &&
        Access::captureOwnedTicket(processor) == firstTicket;
    std::exception_ptr lifecycleError;
    std::thread lifecycle([&] {
      try { host.prepare(48000, 128, 2, 2); }
      catch (...) { lifecycleError = std::current_exception(); }
    });
    const auto suspendedBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while ((!Access::captureSuspended(processor) || Access::captureReadyGeneration(processor) != 0) &&
           std::chrono::steady_clock::now() < suspendedBy)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const bool lifecycleClearedReady = Access::captureSuspended(processor) &&
        Access::captureReadyGeneration(processor) == 0;
    Access::capturePostArmPause(processor, false);
    lifecycle.join();
    if (lifecycleError) std::rethrow_exception(lifecycleError);
    check(published && lifecycleClearedReady && Access::captureWindowIdle(processor),
          "zero-row reprepare missed the published cancellation schedule");
    slots.simulateNext = true;
    for (int block = 0; block < 4; ++block) processHostBlock(host, 64);
    Access::awaitIdle(processor);
    check(Access::stage(processor, 0).a2ProviderActive(),
          "zero-row reprepare did not establish fresh admission");
    Access::observeCaptureDeliveryForTest(processor, {.gpuBlocks = 1, .live = true});
    const auto retiredBy = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (Access::captureWorkerEnabled(processor) && std::chrono::steady_clock::now() < retiredBy)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    for (int block = 0; block < 128; ++block) processHostBlock(host, 64);
    check(!Access::captureWorkerEnabled(processor) && Access::captureWindowIdle(processor) &&
          Access::lastCaptureTicket(processor) == firstTicket && std::filesystem::is_empty(directory),
          "published empty cancellation rearmed a second window");
  }

  // Losing readiness inside BeforePublish never exposed a ticket to the
  // callback. The same worker remains eligible to arm after fresh delivery.
  {
    const auto directory = base.string() + "-unpublished-refusal-retry";
    std::filesystem::create_directories(directory);
    setenv("TONE3000_A2_CAPTURE_DIR", directory.c_str(), 1);
    Host host(createTone3000Vst3);
    unsetenv("TONE3000_A2_CAPTURE_DIR");
    startObservedForResume(host, bytes, true, false);
    auto& processor = static_cast<Processor&>(*host.processor());
    CaptureControlScope scope{processor};
    Access::captureBeforePublishPause(processor, true);
    Access::observeCaptureDeliveryForTest(processor, {.gpuBlocks = 1, .live = true});
    Access::suspendCaptureWorker(processor, false);
    const auto reachedBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (!Access::captureBeforePublishReached(processor) && std::chrono::steady_clock::now() < reachedBy)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const bool reachedBeforePublish = Access::captureBeforePublishReached(processor) &&
        Access::activeWindowTicket(processor) == 0;
    Access::clearCaptureReadyForTest(processor);
    Access::captureBeforePublishPause(processor, false);
    const auto refusedBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (!Access::captureBeforePublishRefused(processor) && std::chrono::steady_clock::now() < refusedBy)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    check(reachedBeforePublish && Access::captureBeforePublishRefused(processor) &&
          Access::captureWindowIdle(processor) && Access::captureWorkerEnabled(processor),
          "pre-publication refusal retired the retryable worker");
    Access::observeCaptureDeliveryForTest(processor, {.gpuBlocks = 1, .live = true});
    const auto armedBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (!Access::captureArmed(processor) && std::chrono::steady_clock::now() < armedBy)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    check(Access::captureArmed(processor) && Access::activeWindowTicket(processor) != 0 &&
          !Access::captureBarrierExpired(processor),
          "pre-publication refusal did not retry after fresh readiness");
  }
}

void checkDeadlineDisposition(const Bytes& bytes, const std::filesystem::path& base) {
  const auto directory = base.string() + "-deadline-verdict";
  std::filesystem::create_directories(directory);
  setenv("TONE3000_A2_CAPTURE_DIR", directory.c_str(), 1);
  Host host(createTone3000Vst3);
  unsetenv("TONE3000_A2_CAPTURE_DIR");
  startObservedForResume(host, bytes, true, false);
  auto& processor = static_cast<Processor&>(*host.processor());
  CaptureControlScope scope{processor};
  Access::captureHealthyDelivery(processor, true);
  Access::pauseCaptureWorkerLoop(processor, 2);
  Access::observeCaptureDeliveryForTest(processor, {.gpuBlocks = 1, .live = true});
  Access::suspendCaptureWorker(processor, false);
  const auto armedBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
  while (!Access::captureArmed(processor) && std::chrono::steady_clock::now() < armedBy)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  check(Access::captureArmed(processor), "deadline verdict control did not arm");
  const auto parkedBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
  while (!Access::captureWorkerLoopReached(processor) && std::chrono::steady_clock::now() < parkedBy)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  check(Access::captureWorkerLoopReached(processor) && !Access::captureBarrierExpired(processor),
        "deadline verdict worker missed its pre-snapshot barrier");
  const auto owned = Access::captureOwnedTicket(processor);
  for (int block = 0; block < 512; ++block) processHostBlock(host, 64);
  auto capture = Access::takeAutomaticAtDeadlineForTest(processor, owned);
  Access::pauseCaptureWorkerLoop(processor, 0);
  check(capture && capture->timing && capture->timing->count == 512 &&
        !capture->exportWindowFailed && !capture->lifecycleDetached && capture->deadlineDetached &&
        std::string_view(t3k::a2CaptureFilenameForExport(*capture)) == "raw.failed.json",
        "deadline disposition changed the frozen callback verdict");
  Access::writeCaptureForTest(processor, std::move(capture));
  check(Access::serializerDeadlineVerdict(processor) == 1,
        "serializer changed the frozen callback verdict");
  std::vector<std::filesystem::path> files;
  const auto writtenBy = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  do {
    files.clear();
    for (const auto& entry : std::filesystem::recursive_directory_iterator(directory))
      if (entry.is_regular_file()) files.push_back(entry.path());
    if (files.size() == 1 && files.front().filename() == "raw.failed.json") break;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  } while (std::chrono::steady_clock::now() < writtenBy);
  check(files.size() == 1 && files.front().filename() == "raw.failed.json",
        "deadline disposition did not serialize one diagnostic file");
  std::ifstream input(files.front(), std::ios::binary);
  const auto raw = nlohmann::json::parse(input);
  check(raw.at("callback_count") == 512, "deadline disposition lost callback rows");
  scope.release();
  check(!Access::captureBarrierExpired(processor),
        "deadline disposition passed after its worker barrier expired");
}

void checkDeadlineCrossingLock(const Bytes& bytes, const std::filesystem::path& base,
                               bool forceGrace = false) {
  const auto directory = base.string() + (forceGrace ? "-deadline-grace-control" : "-deadline-crossing");
  std::filesystem::create_directories(directory);
  setenv("TONE3000_A2_CAPTURE_DIR", directory.c_str(), 1);
  Host host(createTone3000Vst3);
  unsetenv("TONE3000_A2_CAPTURE_DIR");
  startObservedForResume(host, bytes, true, false);
  auto& processor = static_cast<Processor&>(*host.processor());
  CaptureControlScope scope{processor};
  Access::captureHealthyDelivery(processor, true);
  Access::pauseCaptureWorkerLoop(processor, 2);
  Access::observeCaptureDeliveryForTest(processor, {.gpuBlocks = 1, .live = true});
  Access::suspendCaptureWorker(processor, false);
  const auto armedBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
  while (!Access::captureArmed(processor) && std::chrono::steady_clock::now() < armedBy)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  check(Access::captureArmed(processor), "deadline crossing worker did not arm");
  const auto parkedBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
  while (!Access::captureWorkerLoopReached(processor) && std::chrono::steady_clock::now() < parkedBy)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  check(Access::captureWorkerLoopReached(processor), "deadline crossing worker missed pre-snapshot barrier");
  check(!Access::captureBarrierExpired(processor), "deadline crossing pre-snapshot barrier expired");
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
  Access::captureTakeTestClock(processor, deadline - std::chrono::nanoseconds(1), deadline);
  for (int block = 0; block < 512; ++block) {
    pulp::format::ProcessContext context{};
    context.sample_rate = 48000;
    context.num_samples = 64;
    context.position_samples = block * 64;
    context.transport_validity.set(pulp::format::TransportField::SamplePosition, true);
    processHostContext(host, 64, context, block * 64);
  }
  check(Access::completedWindow(processor), "deadline crossing window did not complete");

  auto held = Access::holdCaptureRig(processor);
  Access::pauseCaptureTakeRetry(processor, true);
  if (forceGrace) Access::captureArmDeadlineMs(processor, 500);
  Access::pauseCaptureWorkerLoop(processor, 0);
  const auto enteredBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
  while (!Access::captureTakeRetryReached(processor) && std::chrono::steady_clock::now() < enteredBy)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  const bool entered = Access::captureTakeRetryReached(processor) &&
                       Access::captureTakeClockUsed(processor);
  Access::captureTakeTestClock(processor, deadline + std::chrono::nanoseconds(1), deadline);
  if (forceGrace) {
    // Keep the lock held until the first take expires and the worker enters
    // its separate grace path. Its diagnostic file must not prove the guard.
    Access::pauseCaptureTakeRetry(processor, false);
    const auto graceBy = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (Access::captureGraceTakeCount(processor) == 0 && std::chrono::steady_clock::now() < graceBy)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const bool graceEntered = Access::captureGraceTakeCount(processor) > 0;
    held.unlock();
    check(graceEntered, "forced grace schedule did not reach the grace take");
  } else {
    held.unlock();
    Access::pauseCaptureTakeRetry(processor, false);
  }
  check(entered, "deadline crossing worker did not use the test clock while contending");

  // The serializer first creates raw.json.partial and publishes its final
  // name afterward. Wait for the worker's post-write retirement signal.
  const auto retiredBy = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (Access::captureWorkerEnabled(processor) && std::chrono::steady_clock::now() < retiredBy)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  check(!Access::captureWorkerEnabled(processor), "deadline crossing worker did not retire");
  check(!Access::captureBarrierExpired(processor), "deadline crossing test barrier expired");
  std::vector<std::filesystem::path> files;
  std::size_t partialFiles = 0;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(directory)) {
    if (!entry.is_regular_file()) continue;
    if (entry.path().extension() == ".partial") ++partialFiles;
    else files.push_back(entry.path());
  }
  if (files.size() != 1 || files.front().filename() != "raw.failed.json" || partialFiles != 0) {
    const auto observed = files.empty() ? "<none>" : files.front().filename().string();
    throw std::runtime_error("post-deadline lock acquisition produced a healthy or missing capture; observed=" +
                             observed + "; partial=" + std::to_string(partialFiles));
  }
  std::ifstream input(files.front(), std::ios::binary);
  const auto raw = nlohmann::json::parse(input);
  check(raw.at("callback_count") == 512 && raw.at("callbacks").size() == 512,
        "deadline crossing lost or duplicated callback rows");
  for (int block = 0; block < 512; ++block) {
    const auto& row = raw.at("callbacks").at(block);
    check(row.at("position_valid") == true && row.at("position_samples") == block * 64,
          "deadline crossing changed callback identity or order");
  }
  check(Access::serializerDeadlineVerdict(processor) == 1,
        "deadline crossing changed the completed callback verdict");
  if (forceGrace) {
    check(Access::capturePostAcquireDetachCount(processor) == 0 &&
          Access::capturePostAcquireDeadlineCount(processor) == 0 &&
          Access::captureGraceTakeCount(processor) > 0 &&
          Access::captureContendedTakeSequence(processor) > 0 &&
          Access::captureExpiredTakeSequence(processor) >= Access::captureContendedTakeSequence(processor) &&
          Access::captureClassifiedTakeSequence(processor) == 0,
          "forced grace schedule was mistaken for post-acquire classification");
  } else {
    check(Access::capturePostAcquireDetachCount(processor) == 1 &&
          Access::capturePostAcquireDeadlineCount(processor) == 1 &&
          Access::captureGraceTakeCount(processor) == 0 &&
          Access::captureContendedTakeSequence(processor) > 0 &&
          Access::captureClassifiedTakeSequence(processor) == Access::captureContendedTakeSequence(processor) &&
          Access::captureExpiredTakeSequence(processor) == 0 &&
          Access::captureTakeSequence(processor) == Access::captureContendedTakeSequence(processor),
          "deadline crossing was classified by grace rather than the post-acquire guard");
  }
  host.release();
}

void checkDeadlineBarrierExpiry(const Bytes& bytes, const std::filesystem::path& base) {
  for (const bool retry : {false, true}) {
    const auto directory = base.string() + (retry ? "-retry-barrier-expiry" : "-loop-barrier-expiry");
    std::filesystem::create_directories(directory);
    setenv("TONE3000_A2_CAPTURE_DIR", directory.c_str(), 1);
    Host host(createTone3000Vst3);
    unsetenv("TONE3000_A2_CAPTURE_DIR");
    startObservedForResume(host, bytes, true, false);
    auto& processor = static_cast<Processor&>(*host.processor());
    CaptureControlScope scope{processor};
    Access::pauseCaptureWorkerLoop(processor, retry ? 2 : 1);
    scope.expectBarrierExpiry = true;
    if (retry) {
      Access::captureHealthyDelivery(processor, true);
      Access::observeCaptureDeliveryForTest(processor, {.gpuBlocks = 1, .live = true});
    }
    Access::suspendCaptureWorker(processor, false);
    const auto parkedBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (!Access::captureWorkerLoopReached(processor) && std::chrono::steady_clock::now() < parkedBy)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    check(Access::captureWorkerLoopReached(processor), "barrier-expiry worker did not park");
    std::optional<std::unique_lock<std::mutex>> held;
    if (retry) {
      for (int block = 0; block < 512; ++block) processHostBlock(host, 64);
      held.emplace(Access::holdCaptureRig(processor));
      Access::pauseCaptureTakeRetry(processor, true);
      Access::pauseCaptureWorkerLoop(processor, 0);
      const auto contendedBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
      while (!Access::captureTakeRetryReached(processor) && std::chrono::steady_clock::now() < contendedBy)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      check(Access::captureTakeRetryReached(processor), "retry barrier-expiry worker did not contend");
    }
    const auto expiredBy = std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (!Access::captureBarrierExpired(processor) && std::chrono::steady_clock::now() < expiredBy)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    const bool expired = Access::captureBarrierExpired(processor);
    if (held) held->unlock();
    const auto retiredBy = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (Access::captureWorkerEnabled(processor) && std::chrono::steady_clock::now() < retiredBy)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    check(expired && Access::captureBarrierExpiredClass(processor) == (retry ? 2 : 1) &&
          !Access::captureWorkerEnabled(processor) && std::filesystem::is_empty(directory),
          "expired test barrier fell through into collection");
    host.release();
  }
}

void checkCapturePauseClassExpiry(const Bytes& bytes, const std::filesystem::path& base) {
  for (const std::string_view kind : {"queue", "arm", "before-publish", "post-arm", "writer"}) {
    const auto directory = base.string() + "-pause-expiry-" + std::string(kind);
    std::filesystem::create_directories(directory);
    setenv("TONE3000_A2_CAPTURE_DIR", directory.c_str(), 1);
    Host host(createTone3000Vst3);
    unsetenv("TONE3000_A2_CAPTURE_DIR");
    startObservedForResume(host, bytes, true, false);
    auto& processor = static_cast<Processor&>(*host.processor());
    CaptureControlScope scope{processor};
    scope.expectBarrierExpiry = true;
    if (kind == "writer") {
      Access::pauseCaptureWorkerLoop(processor, 2);
      Access::observeCaptureDeliveryForTest(processor, {.gpuBlocks = 1, .live = true});
      Access::suspendCaptureWorker(processor, false);
      const auto armedBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
      while (!Access::captureArmed(processor) && std::chrono::steady_clock::now() < armedBy)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      check(Access::captureArmed(processor), "writer expiry control did not arm");
      const auto parkedBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
      while (!Access::captureWorkerLoopReached(processor) && std::chrono::steady_clock::now() < parkedBy)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      check(Access::captureWorkerLoopReached(processor), "writer expiry control did not park worker");
      Access::captureHealthyDelivery(processor, true);
      for (int block = 0; block < 511; ++block) processHostBlock(host, 64);
      Access::capturePauseBudget(processor, 20);
      Access::captureWriterPause(processor, true);
      scope.startWriter([&] { processHostBlock(host, 64); });
    } else {
      Access::capturePauseBudget(processor, 20);
      if (kind == "queue") Access::captureAfterQueuePause(processor, true);
      if (kind == "arm") Access::pauseCaptureArm(processor, true);
      if (kind == "before-publish") Access::captureBeforePublishPause(processor, true);
      if (kind == "post-arm") Access::capturePostArmPause(processor, true);
      if (kind != "queue")
        Access::observeCaptureDeliveryForTest(processor, {.gpuBlocks = 1, .live = true});
      Access::suspendCaptureWorker(processor, false);
    }
    const auto reached = [&] {
      if (kind == "queue") return Access::captureAfterQueueReached(processor);
      if (kind == "arm") return Access::captureArmReached(processor);
      if (kind == "before-publish") return Access::captureBeforePublishReached(processor);
      if (kind == "post-arm") return Access::capturePostArmReached(processor);
      return Access::captureWriterReached(processor);
    };
    const auto expiredBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (!Access::captureBarrierExpired(processor) && std::chrono::steady_clock::now() < expiredBy)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const int expectedClass = kind == "queue" ? 3 : kind == "arm" ? 4 :
        kind == "before-publish" ? 5 : kind == "post-arm" ? 6 : 7;
    const bool expiredAtRequestedClass = reached() && Access::captureBarrierExpired(processor) &&
        Access::captureBarrierExpiredClass(processor) == expectedClass;
    scope.joinWriter();
    scope.release();
    const auto retiredBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (Access::captureWorkerEnabled(processor) && std::chrono::steady_clock::now() < retiredBy)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    check(expiredAtRequestedClass && !Access::captureWorkerEnabled(processor) &&
          std::filesystem::is_empty(directory),
          ("pause class silently fell through: " + std::string(kind)).c_str());
  }
  // Exercise the final scope assertion with a real expired queue pause. Its
  // own control is intentionally expected to fail after releasing the pause.
  bool finalExpiryReported = false;
  try {
    const auto directory = base.string() + "-final-expiry-assertion";
    std::filesystem::create_directories(directory);
    setenv("TONE3000_A2_CAPTURE_DIR", directory.c_str(), 1);
    Host host(createTone3000Vst3);
    unsetenv("TONE3000_A2_CAPTURE_DIR");
    startObservedForResume(host, bytes, true, false);
    auto& processor = static_cast<Processor&>(*host.processor());
    CaptureControlScope scope{processor};
    Access::capturePauseBudget(processor, 20);
    Access::captureAfterQueuePause(processor, true);
    Access::suspendCaptureWorker(processor, false);
    const auto expiredBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (!Access::captureBarrierExpired(processor) && std::chrono::steady_clock::now() < expiredBy)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    check(Access::captureBarrierExpired(processor) &&
          Access::captureBarrierExpiredClass(processor) == 3,
          "final expiry control did not expire its queue pause");
  } catch (const std::exception& e) {
    finalExpiryReported = std::string_view(e.what()) ==
        "capture control completed after its test barrier expired";
  }
  check(finalExpiryReported, "final expiry assertion did not report an expired pause");
}

void checkPauseDecisionCAS() {
  for (int kind = 1; kind <= 7; ++kind) {
    auto processor = Access::fixedProcessor();
    Access::capturePauseBudget(*processor, 0);
    Access::setPauseDecisionForTest(*processor, kind, true);
    std::atomic<bool> reached{false}, entered{false}, continueDecision{false};
    bool result = false;
    std::thread worker([&] {
      result = Access::pauseDecisionForTest(*processor, kind, reached, entered, continueDecision);
    });
    const auto enteredBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (!entered.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < enteredBy)
      std::this_thread::yield();
    const bool enteredBeforeRelease = entered.load(std::memory_order_acquire);
    Access::setPauseDecisionForTest(*processor, kind, false);
    continueDecision.store(true, std::memory_order_release);
    worker.join();
    check(enteredBeforeRelease && reached.load(std::memory_order_acquire) && result &&
          !Access::captureBarrierExpired(*processor) && Access::captureBarrierExpiredClass(*processor) == 0,
          "release lost the terminal CAS and allowed a late pause expiry");
  }
  auto processor = Access::fixedProcessor();
  check(Access::expirePauseForTest(*processor, 7) &&
        Access::expirePauseForTest(*processor, 1) &&
        Access::captureBarrierExpiredClass(*processor) == 7,
        "expiry class did not retain the first chronological CAS winner");
}

void checkExpiredPostArmLifecycle(const Bytes& bytes, const std::filesystem::path& base) {
  for (const bool prepare : {false, true}) {
    for (const int rows : {0, 1, 512}) {
      const auto directory = base.string() + (prepare ? "-expired-post-arm-prepare-" :
          "-expired-post-arm-release-") + std::to_string(rows);
      std::filesystem::create_directories(directory);
      setenv("TONE3000_A2_CAPTURE_DIR", directory.c_str(), 1);
      Host host(createTone3000Vst3);
      unsetenv("TONE3000_A2_CAPTURE_DIR");
      startObservedForResume(host, bytes, true, false);
      auto& processor = static_cast<Processor&>(*host.processor());
      CaptureControlScope scope{processor};
      scope.expectBarrierExpiry = true;
      Access::captureHealthyDelivery(processor, true);
      Access::capturePauseBudget(processor, 20);
      Access::capturePostArmPause(processor, true);
      Access::observeCaptureDeliveryForTest(processor, {.gpuBlocks = 1, .live = true});
      Access::suspendCaptureWorker(processor, false);
      const auto retiredBy = std::chrono::steady_clock::now() + std::chrono::seconds(2);
      while (Access::captureWorkerEnabled(processor) && std::chrono::steady_clock::now() < retiredBy)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      check(!Access::captureWorkerEnabled(processor) && Access::captureBarrierExpired(processor) &&
            Access::captureBarrierExpiredClass(processor) == 6 &&
            Access::captureIdentityPublished(processor) &&
            Access::captureOwnedTicket(processor) == Access::activeWindowTicket(processor) &&
            Access::activeWindowTicket(processor) != 0,
            "expired post-arm pause orphaned its published ticket");
      for (int block = 0; block < rows; ++block) processHostBlock(host, 64);
      if (prepare) host.prepare(48000, 128, 2, 2);
      else host.release();
      std::vector<std::filesystem::path> files;
      const auto writtenBy = std::chrono::steady_clock::now() + std::chrono::seconds(2);
      do {
        files.clear();
        for (const auto& entry : std::filesystem::recursive_directory_iterator(directory))
          if (entry.is_regular_file()) files.push_back(entry.path());
        if (rows == 0 || (files.size() == 1 && files.front().extension() == ".json")) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      } while (std::chrono::steady_clock::now() < writtenBy);
      if (rows == 0) {
        check(files.empty() && Access::captureWindowIdle(processor),
              "empty expired post-arm window remained armed after lifecycle");
      } else {
        check(files.size() == 1 && files.front().filename() ==
              (rows == 512 ? "raw.failed.json" : "raw.partial.json"),
              "expired post-arm lifecycle lost or misclassified its rows");
        std::ifstream input(files.front(), std::ios::binary);
        const auto raw = nlohmann::json::parse(input);
        check(raw.at("callback_count") == rows && raw.at("callbacks").size() == rows,
              "expired post-arm lifecycle changed its row count");
      }
    }
  }
}

void checkWritingGrace(const Bytes& bytes, const std::filesystem::path& base) {
  const auto awaitArmed = [](Processor& p, const char* failure) {
    const auto by = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (!Access::captureArmed(p) && std::chrono::steady_clock::now() < by)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    check(Access::captureArmed(p), failure);
  };
  const auto awaitWorkerLoopBarrier = [](Processor& p, const char* failure) {
    const auto by = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (!Access::captureWorkerLoopReached(p) && std::chrono::steady_clock::now() < by)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    check(Access::captureWorkerLoopReached(p), failure);
  };
  const auto workerSawDeadline = [](Processor& p, std::chrono::steady_clock::time_point deadline) {
    const auto by = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (!Access::captureWorkerSawDeadline(p, deadline) && std::chrono::steady_clock::now() < by)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return Access::captureWorkerSawDeadline(p, deadline);
  };
  // A writer finishing inside the grace is exported by the worker without a
  // lifecycle call. Removing the grace must make this control fail.
  {
    const auto directory = base.string() + "-writing-grace";
    std::filesystem::create_directories(directory);
    setenv("TONE3000_A2_CAPTURE_DIR", directory.c_str(), 1);
    Host host(createTone3000Vst3);
    unsetenv("TONE3000_A2_CAPTURE_DIR");
    startObservedForResume(host, bytes, true, false);
    auto& processor = static_cast<Processor&>(*host.processor());
    CaptureControlScope scope{processor};
    Access::pauseCaptureWorkerLoop(processor, 2);
    Access::observeCaptureDeliveryForTest(processor, {.gpuBlocks = 1, .live = true});
    Access::suspendCaptureWorker(processor, false);
    awaitArmed(processor, "writing grace control did not arm");
    awaitWorkerLoopBarrier(processor, "writing grace worker missed its pre-snapshot barrier");
    Access::captureHealthyDelivery(processor, true);
    for (int block = 0; block < 511; ++block) processHostBlock(host, 64);
    Access::captureWriterPause(processor, true);
    scope.startWriter([&] { processHostBlock(host, 64); });
    const auto enteredBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (!Access::captureWriterReached(processor) && std::chrono::steady_clock::now() < enteredBy)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    const bool entered = Access::captureWriterReached(processor);
    // An ordinary post-acquire classification can see Writing and fail to
    // detach. Count that attempt separately from a successful detachment.
    const bool refusedOrdinaryWhileWriting = entered &&
        !Access::attemptExpiredWorkerTakeForTest(processor) &&
        Access::captureTakeClockUsed(processor) &&
        Access::captureTakeTryLockFailures(processor) == 0 &&
        Access::capturePostAcquireDeadlineCount(processor) == 1 &&
        Access::capturePostAcquireDetachCount(processor) == 0;
    Access::captureGraceMs(processor, 500);
    Access::captureArmDeadlineMs(processor, 100);
    Access::pauseCaptureWorkerLoop(processor, 0);
    const bool sawDeadline = workerSawDeadline(processor, Access::captureArmDeadline(processor));
    const auto graceBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(600);
    while (Access::captureGraceSawWritingCount(processor) == 0 &&
           std::chrono::steady_clock::now() < graceBy)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const bool enteredGraceWhileWriterPaused = Access::captureGraceSawWritingCount(processor) > 0 &&
        Access::captureWriterReached(processor);
    scope.joinWriter();
    scope.release();
    check(sawDeadline && entered && refusedOrdinaryWhileWriting && enteredGraceWhileWriterPaused &&
          Access::capturePostAcquireDetachCount(processor) == 0 &&
          !Access::captureBarrierExpired(processor),
          "writing grace did not enter the grace take with the writer paused");
    std::filesystem::path output;
    const auto writtenBy = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (output.empty() && std::chrono::steady_clock::now() < writtenBy) {
      for (const auto& entry : std::filesystem::directory_iterator(directory)) {
        const auto candidate = entry.path() / "raw.failed.json";
        if (std::filesystem::is_regular_file(candidate)) output = candidate;
      }
      if (output.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    check(entered && !output.empty(), "in-grace callback was not exported by its worker");
    std::ifstream input(output, std::ios::binary);
    const auto raw = nlohmann::json::parse(input);
    check(raw.at("callback_count") == 512, "in-grace callback lost its final row");
    check(Access::captureGraceTakeCount(processor) > 0 &&
          Access::captureGraceSawWritingCount(processor) > 0 &&
          Access::captureGraceSuccessfulTakeCount(processor) == 1 &&
          Access::captureGraceTakeCount(processor) >= 2 &&
          Access::capturePostAcquireDetachCount(processor) == 0 &&
          !Access::captureBarrierExpired(processor),
          "writing grace file came from ordinary collection or an expired barrier");
  }
}

void checkAutomaticCaptureExport(const Bytes& bytes, const std::filesystem::path& base) {
  checkWriterThreadExceptionRelay();
  checkPauseDecisionCAS();
  checkIndependentWindowInterleavings();
  checkOwnerPublicationRace(bytes, base);
  checkPublishedCancellationRetires(bytes, base);
  checkDeadlineDisposition(bytes, base);
  checkDeadlineCrossingLock(bytes, base);
  checkDeadlineCrossingLock(bytes, base, true);
  checkDeadlineBarrierExpiry(bytes, base);
  checkCapturePauseClassExpiry(bytes, base);
  checkExpiredPostArmLifecycle(bytes, base);
  using Factory = std::unique_ptr<pulp::format::Processor>(*)();
  const auto waitForArmed = [](Processor& processor, std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    do {
      if (Access::captureArmed(processor)) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    } while (std::chrono::steady_clock::now() < deadline);
    return Access::captureArmed(processor);
  };
  const auto awaitArmed = [&](Processor& processor, std::string_view control) {
    check(waitForArmed(processor, std::chrono::milliseconds(500)), control.data());
  };
  const auto awaitWorkerLoopBarrier = [](Processor& processor, const char* failure) {
    const auto by = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (!Access::captureWorkerLoopReached(processor) && std::chrono::steady_clock::now() < by)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    check(Access::captureWorkerLoopReached(processor), failure);
  };
  const auto workerSawDeadline = [](Processor& processor,
                                    std::chrono::steady_clock::time_point deadline) {
    const auto by = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (!Access::captureWorkerSawDeadline(processor, deadline) && std::chrono::steady_clock::now() < by)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return Access::captureWorkerSawDeadline(processor, deadline);
  };
  const auto awaitWorkerDeadline = [&](Processor& processor,
                                       std::chrono::steady_clock::time_point deadline,
                                       const char* failure) {
    check(workerSawDeadline(processor, deadline), failure);
  };
  const std::array<std::pair<std::string_view, Factory>, 5> formats{{
      {"vst3", createTone3000Vst3}, {"au", createTone3000Au},
      {"clap", createTone3000Clap}, {"aax", createTone3000Aax},
      {"standalone", createTone3000Standalone}}};
  const auto ordinaryDirectory = base.string() + "-ordinary";
  {
    Processor gate(std::string{});
    for (int i = 0; i < 120; ++i)
      Access::observeCaptureDeliveryForTest(gate, {.gpuBlocks = 0, .live = false, .protectedAudio = true});
    check(Access::captureReadyGeneration(gate) == 0, "warmup observations promoted automatic capture");
    Access::observeCaptureDeliveryForTest(gate, {.gpuBlocks = 0, .live = true});
    check(Access::captureReadyGeneration(gate) == 0, "live without an actual GPU delivery promoted capture");
    Access::observeCaptureDeliveryForTest(gate, {.gpuBlocks = 1, .live = true});
    check(Access::captureReadyGeneration(gate) != 0, "first live GPU delivery did not promote capture");
    Access::observeCaptureDeliveryForTest(gate, {.gpuBlocks = 1, .live = false});
    check(Access::captureReadyGeneration(gate) == 0, "a later nonlive observation kept capture ready");
  }
#if !defined(_WIN32)
  // Exercise the actual export worker, not only its predicate. Removing the
  // worker readiness gate would arm during this simulated 120-callback warmup.
  {
    const auto directory = base.string() + "-worker-promotion";
    std::filesystem::create_directories(directory);
    setenv("TONE3000_A2_CAPTURE_DIR", directory.c_str(), 1);
    Host host(createTone3000Vst3);
    unsetenv("TONE3000_A2_CAPTURE_DIR");
    startObservedForResume(host, bytes, false, false);
    auto& processor = static_cast<Processor&>(*host.processor());
    CaptureControlScope scope{processor};
    for (int i = 0; i < 120; ++i)
      Access::observeCaptureDeliveryForTest(processor,
          {.gpuBlocks = 0, .live = false, .protectedAudio = true});
    check(!waitForArmed(processor, std::chrono::milliseconds(80)) &&
          std::filesystem::is_empty(directory),
          "the bounded wait did not refuse arming before live GPU delivery");
    Access::pauseCaptureArm(processor, true);
    Access::observeCaptureDeliveryForTest(processor, {.gpuBlocks = 1, .live = true});
    for (int i = 0; i < 100 && !Access::captureArmReached(processor); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    check(Access::captureArmReached(processor), "worker did not reach delayed arm checkpoint");
    Access::observeCaptureDeliveryForTest(processor, {.gpuBlocks = 1, .live = false});
    Access::pauseCaptureArm(processor, false);
    const auto refusedBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (!Access::captureWorkerAttempted(processor) && std::chrono::steady_clock::now() < refusedBy)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    check(Access::captureWorkerAttempted(processor) && !Access::captureArmed(processor),
          "cleared readiness armed through the worker race");
    Access::observeCaptureDeliveryForTest(processor, {.gpuBlocks = 2, .live = true});
    awaitArmed(processor, "worker did not arm after positive live delivery");
  }
  // The production worker has a finite arming deadline. Shorten only this
  // headless instance, keep it unadmitted, and observe terminal refusal
  // through an atomic rather than a rig-mutex readiness probe.
  {
    const auto directory = base.string() + "-arm-timeout";
    std::filesystem::create_directories(directory);
    setenv("TONE3000_A2_CAPTURE_DIR", directory.c_str(), 1);
    Host host(createTone3000Vst3);
    unsetenv("TONE3000_A2_CAPTURE_DIR");
    auto& processor = static_cast<Processor&>(*host.processor());
    CaptureControlScope scope{processor};
    Access::captureArmDeadlineMs(processor, 150);
    awaitWorkerDeadline(processor, Access::captureArmDeadline(processor),
                        "unadmitted worker did not consume its short deadline");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (Access::captureWorkerEnabled(processor) && std::chrono::steady_clock::now() < deadline)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    check(!Access::captureWorkerEnabled(processor) && !Access::captureArmed(processor) &&
          std::filesystem::is_empty(directory),
          "unadmitted export worker exceeded its arm deadline or wrote a file");
  }
  // A contended rig mutex must not turn the worker's deadline into an
  // unbounded lock acquisition.
  {
    const auto directory = base.string() + "-arm-lock-timeout";
    std::filesystem::create_directories(directory);
    setenv("TONE3000_A2_CAPTURE_DIR", directory.c_str(), 1);
    Host host(createTone3000Vst3);
    unsetenv("TONE3000_A2_CAPTURE_DIR");
    startObservedForResume(host, bytes, true, false);
    auto& processor = static_cast<Processor&>(*host.processor());
    CaptureControlScope scope{processor};
    Access::pauseCaptureWorkerLoop(processor, 1);
    awaitWorkerLoopBarrier(processor, "arm-lock worker missed its pre-snapshot barrier");
    Access::captureArmDeadlineMs(processor, 150);
    Access::observeCaptureDeliveryForTest(processor, {.gpuBlocks = 1, .live = true});
    auto held = Access::holdCaptureRig(processor);
    Access::suspendCaptureWorker(processor, false);
    Access::pauseCaptureWorkerLoop(processor, 0);
    awaitWorkerDeadline(processor, Access::captureArmDeadline(processor),
                        "arm-lock worker used its stale deadline");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (Access::captureWorkerEnabled(processor) && std::chrono::steady_clock::now() < deadline)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    const bool refused = !Access::captureWorkerEnabled(processor) && !Access::captureArmed(processor);
    held.unlock();
    check(refused && std::filesystem::is_empty(directory) &&
          Access::captureArmStartedBeforeDeadline(processor) > 0 &&
          Access::captureArmTryLockFailures(processor) > 0 &&
          !Access::captureBarrierExpired(processor),
          "rig mutex contention was not attempted and bounded by the arm deadline");
  }
  // Astra: release of a zero-row armed window while suspended must reconcile
  // cancellation without reactivation, then terminate at the same deadline.
  {
    const auto directory = base.string() + "-suspended-empty-cancel";
    std::filesystem::create_directories(directory);
    setenv("TONE3000_A2_CAPTURE_DIR", directory.c_str(), 1);
    Host host(createTone3000Vst3);
    unsetenv("TONE3000_A2_CAPTURE_DIR");
    startObservedForResume(host, bytes, true, false);
    auto& processor = static_cast<Processor&>(*host.processor());
    CaptureControlScope scope{processor};
    Access::pauseCaptureWorkerLoop(processor, 2);
    Access::observeCaptureDeliveryForTest(processor, {.gpuBlocks = 1, .live = true});
    Access::suspendCaptureWorker(processor, false);
    awaitArmed(processor, "zero-row worker did not arm before suspended cancellation");
    awaitWorkerLoopBarrier(processor, "zero-row worker missed its armed barrier");
    Access::suspendCaptureWorker(processor, true);
    host.release();
    Access::pauseCaptureWorkerLoop(processor, 0);
    const auto reconciledBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
    while (!Access::captureWorkerReconciled(processor) && std::chrono::steady_clock::now() < reconciledBy)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    check(Access::captureWorkerReconciled(processor) && !Access::captureArmed(processor) &&
          Access::captureWindowIdle(processor),
          "suspended empty release left the worker armed");
    const auto refusedBy = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (Access::captureWorkerEnabled(processor) && std::chrono::steady_clock::now() < refusedBy)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    scope.release();
    check(!Access::captureWorkerEnabled(processor) && std::filesystem::is_empty(directory) &&
          !Access::captureBarrierExpired(processor),
          "suspended empty release exceeded the worker deadline");
  }
  // A completed armed window waiting on a contended rig mutex must also stop
  // at the same deadline. Release then exports the retained rows itself.
  {
    const auto directory = base.string() + "-collection-lock-timeout";
    std::filesystem::create_directories(directory);
    setenv("TONE3000_A2_CAPTURE_DIR", directory.c_str(), 1);
    Host host(createTone3000Vst3);
    unsetenv("TONE3000_A2_CAPTURE_DIR");
    startObservedForResume(host, bytes, true, false);
    auto& processor = static_cast<Processor&>(*host.processor());
    CaptureControlScope scope{processor};
    Access::pauseCaptureWorkerLoop(processor, 2);
    Access::observeCaptureDeliveryForTest(processor, {.gpuBlocks = 1, .live = true});
    Access::suspendCaptureWorker(processor, false);
    awaitArmed(processor, "collection lock control did not arm");
    awaitWorkerLoopBarrier(processor, "collection worker missed its pre-snapshot barrier");
    Access::captureHealthyDelivery(processor, true);
    for (int block = 0; block < 512; ++block) processHostBlock(host, 64);
    auto held = Access::holdCaptureRig(processor);
    Access::captureGraceMs(processor, 120);
    Access::captureArmDeadlineMs(processor, 150);
    Access::pauseCaptureWorkerLoop(processor, 0);
    awaitWorkerDeadline(processor, Access::captureArmDeadline(processor),
                        "collection worker used its stale deadline");
    const auto refusedBy = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (Access::captureWorkerEnabled(processor) && std::chrono::steady_clock::now() < refusedBy)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    const bool bounded = !Access::captureWorkerEnabled(processor);
    const bool attemptedCollection = Access::captureTakeSequence(processor) > 0 &&
        Access::captureTakeTryLockFailures(processor) > 0;
    held.unlock();
    host.release();
    std::filesystem::path output;
    const auto writtenBy = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (output.empty() && std::chrono::steady_clock::now() < writtenBy) {
      for (const auto& entry : std::filesystem::directory_iterator(directory)) {
        const auto candidate = entry.path() / "raw.failed.json";
        if (std::filesystem::is_regular_file(candidate)) output = candidate;
      }
      if (output.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    check(bounded && attemptedCollection && !Access::captureBarrierExpired(processor) && !output.empty(),
          "armed collection lock was not attempted and durably exported");
    std::ifstream input(output, std::ios::binary);
    const auto raw = nlohmann::json::parse(input);
    check(raw.at("callback_count") == 512 && raw.at("callbacks").size() == 512,
          "armed collection lock discarded completed rows");
  }
  // The destructor is the final control-side owner when no release call
  // follows an expired worker. It must write the retained complete window.
  {
    const auto directory = base.string() + "-destruction-after-expiry";
    std::filesystem::create_directories(directory);
    {
      setenv("TONE3000_A2_CAPTURE_DIR", directory.c_str(), 1);
      Host host(createTone3000Vst3);
      unsetenv("TONE3000_A2_CAPTURE_DIR");
      startObservedForResume(host, bytes, true, false);
      auto& processor = static_cast<Processor&>(*host.processor());
      CaptureControlScope scope{processor};
      Access::pauseCaptureWorkerLoop(processor, 2);
      Access::observeCaptureDeliveryForTest(processor, {.gpuBlocks = 1, .live = true});
      Access::suspendCaptureWorker(processor, false);
      awaitArmed(processor, "destruction expiry control did not arm");
      awaitWorkerLoopBarrier(processor, "destruction worker missed its pre-snapshot barrier");
      Access::captureHealthyDelivery(processor, true);
      for (int block = 0; block < 512; ++block) processHostBlock(host, 64);
      auto held = Access::holdCaptureRig(processor);
      Access::captureGraceMs(processor, 120);
      Access::captureArmDeadlineMs(processor, 100);
      Access::pauseCaptureWorkerLoop(processor, 0);
      awaitWorkerDeadline(processor, Access::captureArmDeadline(processor),
                          "destruction worker used its stale deadline");
      const auto expiredBy = std::chrono::steady_clock::now() + std::chrono::seconds(2);
      while (Access::captureWorkerEnabled(processor) && std::chrono::steady_clock::now() < expiredBy)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      const bool expired = !Access::captureWorkerEnabled(processor);
      const bool attemptedCollection = Access::captureTakeSequence(processor) > 0 &&
          Access::captureTakeTryLockFailures(processor) > 0;
      held.unlock();
      check(expired && attemptedCollection && !Access::captureBarrierExpired(processor),
            "destruction expiry worker did not attempt collection and retire");
    }
    std::filesystem::path output;
    for (const auto& entry : std::filesystem::directory_iterator(directory)) {
      const auto candidate = entry.path() / "raw.failed.json";
      if (std::filesystem::is_regular_file(candidate)) output = candidate;
    }
    check(!output.empty(), "destruction did not durably export an expired complete window");
    std::ifstream input(output, std::ios::binary);
    const auto raw = nlohmann::json::parse(input);
    check(raw.at("callback_count") == 512, "destruction lost the expired complete window");
  }
  // Astra: callback 512 owns Writing across the bounded expiry. Release must
  // export its completed rows after the worker retires, not orphan the window.
  {
    const auto directory = base.string() + "-writing-expiry";
    std::filesystem::create_directories(directory);
    setenv("TONE3000_A2_CAPTURE_DIR", directory.c_str(), 1);
    Host host(createTone3000Vst3);
    unsetenv("TONE3000_A2_CAPTURE_DIR");
    startObservedForResume(host, bytes, true, false);
    auto& processor = static_cast<Processor&>(*host.processor());
    CaptureControlScope scope{processor};
    Access::pauseCaptureWorkerLoop(processor, 2);
    Access::observeCaptureDeliveryForTest(processor, {.gpuBlocks = 1, .live = true});
    Access::suspendCaptureWorker(processor, false);
    awaitArmed(processor, "writing expiry control did not arm");
    awaitWorkerLoopBarrier(processor, "writing expiry worker missed its pre-snapshot barrier");
    Access::captureHealthyDelivery(processor, true);
    for (int block = 0; block < 511; ++block) processHostBlock(host, 64);
    Access::captureWriterPause(processor, true);
    scope.startWriter([&] { processHostBlock(host, 64); });
    const auto enteredBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (!Access::captureWriterReached(processor) && std::chrono::steady_clock::now() < enteredBy)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    const bool entered = Access::captureWriterReached(processor);
    Access::captureGraceMs(processor, 120);
    Access::captureArmDeadlineMs(processor, 100);
    Access::pauseCaptureWorkerLoop(processor, 0);
    const bool sawDeadline = workerSawDeadline(processor, Access::captureArmDeadline(processor));
    const auto expiredBy = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (Access::captureWorkerEnabled(processor) && std::chrono::steady_clock::now() < expiredBy)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    const bool retired = !Access::captureWorkerEnabled(processor);
    scope.joinWriter();
    const bool retainedBeforeRelease = !Access::captureWindowIdle(processor) &&
        std::filesystem::is_empty(directory);
    scope.release();
    check(entered && sawDeadline && retired && retainedBeforeRelease &&
          !Access::captureBarrierExpired(processor),
          "writing callback did not outlive the bounded worker");
    host.release();
    std::filesystem::path output;
    const auto writtenBy = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (output.empty() && std::chrono::steady_clock::now() < writtenBy) {
      for (const auto& entry : std::filesystem::directory_iterator(directory)) {
        const auto candidate = entry.path() / "raw.failed.json";
        if (std::filesystem::is_regular_file(candidate)) output = candidate;
      }
      if (output.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    check(!output.empty(), "writing expiry did not durably export a diagnostic file");
    std::ifstream input(output, std::ios::binary);
    const auto raw = nlohmann::json::parse(input);
    check(raw.at("callback_count") == 512 && raw.at("callbacks").size() == 512,
          "writing expiry lost callback 512");
    check(!Access::captureBarrierExpired(processor), "writing expiry barrier expired after lifecycle export");
  }
  checkWritingGrace(bytes, base);
  // Clear readiness after window allocation but before its ticket is
  // published. The worker must refuse without ever exposing a ticket.
  for (const bool expired : {false, true}) {
    const auto directory = base.string() + (expired ? "-before-publish-timeout" : "-before-publish");
    std::filesystem::create_directories(directory);
    setenv("TONE3000_A2_CAPTURE_DIR", directory.c_str(), 1);
    Host host(createTone3000Vst3);
    unsetenv("TONE3000_A2_CAPTURE_DIR");
    startObservedForResume(host, bytes, true, false);
    auto& processor = static_cast<Processor&>(*host.processor());
    CaptureControlScope scope{processor};
    Access::pauseCaptureWorkerLoop(processor, 1);
    awaitWorkerLoopBarrier(processor, "pre-publication worker missed its pre-snapshot barrier");
    if (expired) Access::captureArmDeadlineMs(processor, 300);
    Access::captureBeforePublishPause(processor, true);
    Access::suspendCaptureWorker(processor, false);
    Access::observeCaptureDeliveryForTest(processor, {.gpuBlocks = 1, .live = true});
    Access::pauseCaptureWorkerLoop(processor, 0);
    if (expired) awaitWorkerDeadline(processor, Access::captureArmDeadline(processor),
                                     "pre-publication expiry used a stale deadline");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (!Access::captureBeforePublishReached(processor) &&
           std::chrono::steady_clock::now() < deadline)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    check(Access::captureBeforePublishReached(processor),
          "worker did not reach the pre-publication checkpoint");
    if (expired)
      std::this_thread::sleep_until(Access::captureArmDeadline(processor) + std::chrono::milliseconds(1));
    else
      Access::clearCaptureReadyForTest(processor);
    Access::captureBeforePublishPause(processor, false);
    const auto refusedBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (!Access::captureBeforePublishRefused(processor) &&
           std::chrono::steady_clock::now() < refusedBy)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    check(Access::captureBeforePublishRefused(processor) && Access::captureWindowIdle(processor) &&
          !Access::captureArmed(processor) && std::filesystem::is_empty(directory) &&
          !Access::captureBarrierExpired(processor),
          expired ? "expired arm deadline published an automatic ticket" :
                    "cleared readiness published an automatic ticket");
  }
#endif
  std::filesystem::create_directories(ordinaryDirectory);
#if !defined(_WIN32)
  for (const char* retired : {"TONE3000_A2_CAPTURE_START_SAMPLE", "TONE3000_A2_CAPTURE_START_NS"}) {
    for (const char* value : {"6400", ""}) {
      const auto directory = base.string() + "-retired-" + retired + (value[0] ? "-set" : "-empty");
      std::filesystem::create_directories(directory);
      setenv(retired, value, 1);
      setenv("TONE3000_A2_CAPTURE_DIR", directory.c_str(), 1);
      Host refused(createTone3000Vst3);
      unsetenv("TONE3000_A2_CAPTURE_DIR");
      auto& processor = static_cast<Processor&>(*refused.processor());
      check(!Access::captureWorkerRunning(processor) &&
            !processor.enableA2CaptureExport(directory, "vst3"),
            "a retired common-boundary setting started an export worker");
      startObservedForResume(refused, bytes);
      for (int block = 0; block < 600; ++block) processHostBlock(refused, 64);
      check(!Access::captureArmed(processor) && std::filesystem::is_empty(directory),
            "a retired boundary armed or wrote raw.json");
      unsetenv(retired);
    }
  }
#endif
#if defined(_WIN32)
  _putenv_s("TONE3000_A2_CAPTURE_DIR", "");
#else
  unsetenv("TONE3000_A2_CAPTURE_DIR");
#endif
  {
    Host defaultHost(createTone3000Vst3);
    auto& defaultProcessor = static_cast<Processor&>(*defaultHost.processor());
    check(!Access::captureWorkerRunning(defaultProcessor), "Default factory started capture I/O");
    startObservedForResume(defaultHost, bytes);
    for (int block = 0; block < 600; ++block) processHostBlock(defaultHost, 64);
    check(!Access::captureWorkerRunning(defaultProcessor) &&
          std::filesystem::is_empty(ordinaryDirectory), "Default playback wrote capture evidence");
  }
#if !defined(_WIN32)
  setenv("TONE3000_A2_CAPTURE_DIR", "", 1);
  {
    Host emptyHost(createTone3000Vst3);
    auto& emptyProcessor = static_cast<Processor&>(*emptyHost.processor());
    check(!Access::captureWorkerRunning(emptyProcessor), "Empty capture directory started I/O");
    startObservedForResume(emptyHost, bytes);
    for (int block = 0; block < 600; ++block) processHostBlock(emptyHost, 64);
    check(!Access::captureWorkerRunning(emptyProcessor) &&
          std::filesystem::is_empty(ordinaryDirectory), "Empty directory wrote capture evidence");
  }
  unsetenv("TONE3000_A2_CAPTURE_DIR");
#endif
  auto ordinary = createTone3000Vst3();
  auto& ordinaryProcessor = static_cast<Processor&>(*ordinary);
#if !defined(_WIN32)
  const auto link = base.string() + "-symlink";
  std::filesystem::create_directory_symlink(ordinaryDirectory, link);
  const auto parentLink = base.string() + "-parent-symlink";
  std::filesystem::create_directories(parentLink);
  std::filesystem::create_directory_symlink(ordinaryDirectory,
                                           std::filesystem::path(parentLink) / "redirect");
  const auto permissive = base.string() + "-permissive";
  std::filesystem::create_directories(permissive);
  std::filesystem::permissions(permissive, std::filesystem::perms::all,
                               std::filesystem::perm_options::replace);
  const bool permissiveRefused = !ordinaryProcessor.enableA2CaptureExport(permissive, "vst3");
  std::filesystem::permissions(permissive, std::filesystem::perms::owner_all,
                               std::filesystem::perm_options::replace);
#endif
  check(!ordinaryProcessor.enableA2CaptureExport(base.string() + "-missing", "vst3") &&
        !ordinaryProcessor.enableA2CaptureExport("relative-capture", "vst3") &&
        !ordinaryProcessor.enableA2CaptureExport(std::filesystem::path(ordinaryDirectory) / ".." /
                                                std::filesystem::path(ordinaryDirectory).filename(), "vst3") &&
#if !defined(_WIN32)
        !ordinaryProcessor.enableA2CaptureExport(link, "vst3") &&
        !ordinaryProcessor.enableA2CaptureExport(std::filesystem::path(parentLink) / "redirect", "vst3") &&
        permissiveRefused &&
#endif
        !ordinaryProcessor.enableA2CaptureExport(ordinaryDirectory, "unknown") &&
        ordinaryProcessor.enableA2CaptureExport(ordinaryDirectory, "vst3"),
        "Ordinary format creation unexpectedly started the capture worker");
  ordinary.reset();
  for (const auto& [format, factory] : formats) {
    const auto directory = base.string() + "-" + std::string(format);
    std::filesystem::create_directories(directory);
#if defined(_WIN32)
    _putenv_s("TONE3000_A2_CAPTURE_DIR", directory.c_str());
#else
    setenv("TONE3000_A2_CAPTURE_DIR", directory.c_str(), 1);
#endif
    Host host(factory);
#if defined(_WIN32)
    _putenv_s("TONE3000_A2_CAPTURE_DIR", "");
#else
    unsetenv("TONE3000_A2_CAPTURE_DIR");
#endif
    startObservedForResume(host, bytes, false, true, false);
    awaitArmed(static_cast<Processor&>(*host.processor()),
               "Opt-in format worker did not arm after synthetic live delivery");
    std::filesystem::path rawFile;
    for (int block = 0; block < 2048 && rawFile.empty(); ++block) {
      processHostBlock(host, 64);
      if (block % 32 == 31) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        for (const auto& entry : std::filesystem::directory_iterator(directory)) {
          const auto candidate = entry.path() / "raw.failed.json";
          if (std::filesystem::is_regular_file(candidate)) rawFile = candidate;
        }
      }
    }
    if (rawFile.empty()) {
      auto& processor = static_cast<Processor&>(*host.processor());
      CaptureControlScope scope{processor};
      const auto status = processor.gpuStatus();
      std::cerr << "capture export missing format=" << format
                << " armed=" << Access::captureArmed(processor)
                << " ready=" << Access::captureReadyGeneration(processor)
                << " active=" << status.activeA2GpuStages << '\n';
    }
    check(!rawFile.empty(), "Opt-in format factory never wrote its actual callback capture");
#if !defined(_WIN32)
    const auto fileMode = std::filesystem::status(rawFile).permissions();
    const auto folderMode = std::filesystem::status(rawFile.parent_path()).permissions();
    check((fileMode & std::filesystem::perms::all) ==
              (std::filesystem::perms::owner_read | std::filesystem::perms::owner_write) &&
          (folderMode & std::filesystem::perms::all) == std::filesystem::perms::owner_all,
          "Raw capture file or folder was not private");
#endif
    std::ifstream input(rawFile, std::ios::binary);
    const auto raw = nlohmann::json::parse(input);
    check(raw.at("schema") == "tone3000.raw-a2-capture.v1" &&
          raw.at("callback_count") == 512 && raw.at("callbacks").size() == 512 &&
          raw.at("schedule_valid") == false && raw.at("worker_mode") == "none" &&
          raw.at("process_id").get<std::int64_t>() > 0 &&
          raw.at("instance_id").get<std::int64_t>() > 0 &&
          rawFile.parent_path().filename().string().starts_with("a2-" + std::string(format) + "-"),
          "Format export did not preserve the raw 512-callback window");
  }
#if !defined(_WIN32)
  // Each of the six counter checks gets a separate before/after fault so
  // removing any one check changes the actual worker's output filename.
  for (int fault = 0; fault < 7; ++fault) {
    const auto directory = base.string() + "-filename-" + std::to_string(fault);
    std::filesystem::create_directories(directory);
    setenv("TONE3000_A2_CAPTURE_DIR", directory.c_str(), 1);
    Host host(createTone3000Vst3);
    unsetenv("TONE3000_A2_CAPTURE_DIR");
    startObservedForResume(host, bytes, true, false);
    auto& processor = static_cast<Processor&>(*host.processor());
    CaptureControlScope scope{processor};
    Access::captureHealthyDelivery(processor, true, fault == 1 || fault == 2,
                                   fault == 3 || fault == 4, fault == 5 || fault == 6);
    if (fault == 0) Access::pauseCaptureWorkerLoop(processor, 2);
    Access::suspendCaptureWorker(processor, false);
    processHostBlock(host, 64); // First positive live delivery promotes the worker.
    awaitArmed(processor, "Synthetic healthy delivery did not arm the format worker");
    if (fault == 0) awaitWorkerLoopBarrier(processor, "healthy filename worker missed its armed barrier");
    Access::captureCounterSide(processor, fault == 0 ? 0 : 1 + ((fault - 1) & 1));
    if (fault == 0) Access::suspendCaptureWorker(processor, true);
    for (int block = 0; block < 512; ++block) processHostBlock(host, 64);
    if (fault == 0) {
      Access::observeCaptureDeliveryForTest(processor, {.gpuBlocks = 1, .live = false});
      Access::suspendCaptureWorker(processor, false);
      Access::pauseCaptureWorkerLoop(processor, 0);
    }
    const auto expected = fault ? "raw.failed.json" : "raw.json";
    std::filesystem::path output;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (output.empty() && std::chrono::steady_clock::now() < deadline) {
      for (const auto& entry : std::filesystem::directory_iterator(directory)) {
        const auto candidate = entry.path() / expected;
        if (std::filesystem::is_regular_file(candidate)) output = candidate;
      }
      if (output.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    check(!output.empty(), "Complete healthy/failed trace got the wrong export filename");
    std::ifstream input(output, std::ios::binary);
    const auto raw = nlohmann::json::parse(input);
    const auto& first = raw.at("callbacks").at(0);
    check(raw.at("callback_count") == 512 && raw.at("callbacks").size() == 512 &&
          first.at("before").at("fallback_blocks") == static_cast<int>(fault == 1) &&
          first.at("after").at("fallback_blocks") == static_cast<int>(fault == 2) &&
          first.at("before").at("dropouts") == static_cast<int>(fault == 3) &&
          first.at("after").at("dropouts") == static_cast<int>(fault == 4) &&
          first.at("before").at("protected_cpu_blocks") == static_cast<int>(fault == 5) &&
          first.at("after").at("protected_cpu_blocks") == static_cast<int>(fault == 6),
          "Filename control did not preserve the planted counter");
    scope.release();
    check(!Access::captureBarrierExpired(processor),
          fault == 0 ? "healthy filename barrier expired" : "counter filename barrier expired");
  }
  // Astra: the raced callback finishes before the post-publication rollback.
  // A partial nonempty window may be failed, but its first row cannot vanish.
  {
    const auto directory = base.string() + "-ticket-race";
    std::filesystem::create_directories(directory);
    setenv("TONE3000_A2_CAPTURE_DIR", directory.c_str(), 1);
    Host host(createTone3000Vst3);
    unsetenv("TONE3000_A2_CAPTURE_DIR");
    startObservedForResume(host, bytes, true, false);
    auto& processor = static_cast<Processor&>(*host.processor());
    CaptureControlScope scope{processor};
    Access::captureHealthyDelivery(processor, true);
    Access::capturePostArmPause(processor, true);
    Access::captureWriterPause(processor, true);
    Access::suspendCaptureWorker(processor, false);
    processHostBlock(host, 64);
    const auto reached = [&](auto predicate, std::chrono::milliseconds timeout) {
      const auto deadline = std::chrono::steady_clock::now() + timeout;
      while (!predicate() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      return predicate();
    };
    check(reached([&] { return Access::capturePostArmReached(processor); }, std::chrono::milliseconds(500)),
          "Worker did not reach the post-publication checkpoint");
    scope.startWriter([&] { processHostBlock(host, 64); });
    const bool writerReached = reached([&] { return Access::captureWriterReached(processor); },
                                       std::chrono::milliseconds(500));
    Access::captureWriterPause(processor, false);
    scope.joinWriter();
    Access::clearCaptureReadyForTest(processor);
    Access::capturePostArmPause(processor, false);
    const bool workerReturned = waitForArmed(processor, std::chrono::milliseconds(500));
    check(writerReached && workerReturned, "Concurrent callback did not retain the raced capture");
    for (int block = 1; block < 512; ++block) processHostBlock(host, 64);
    std::filesystem::path failed;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (failed.empty() && std::chrono::steady_clock::now() < deadline) {
      for (const auto& entry : std::filesystem::directory_iterator(directory)) {
        const auto candidate = entry.path() / "raw.failed.json";
        if (std::filesystem::is_regular_file(candidate)) failed = candidate;
      }
      if (failed.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    check(!failed.empty(), "Raced published ticket became a healthy export");
    std::ifstream input(failed, std::ios::binary);
    const auto raw = nlohmann::json::parse(input);
    check(raw.at("callback_count") == 512 && raw.at("callbacks").size() == 512,
          "Raced callback was lost or the diagnostic window was short");
  }
#endif
  const auto partialDirectory = base.string() + "-partial";
  std::filesystem::create_directories(partialDirectory);
#if defined(_WIN32)
  _putenv_s("TONE3000_A2_CAPTURE_DIR", partialDirectory.c_str());
#else
  setenv("TONE3000_A2_CAPTURE_DIR", partialDirectory.c_str(), 1);
#endif
  Host partialHost(createTone3000Clap);
#if defined(_WIN32)
  _putenv_s("TONE3000_A2_CAPTURE_DIR", "");
#else
  unsetenv("TONE3000_A2_CAPTURE_DIR");
#endif
  startObservedForResume(partialHost, bytes, true);
  auto& partialProcessor = static_cast<Processor&>(*partialHost.processor());
  CaptureControlScope partialScope{partialProcessor};
  Access::suspendCaptureWorker(partialProcessor, false);
  awaitArmed(partialProcessor, "Partial capture did not arm within 500 ms");
  for (int block = 0; block < 40; ++block) processHostBlock(partialHost, 64);
  partialProcessor.release();
  std::filesystem::path partialFile;
  for (int attempt = 0; attempt < 100 && partialFile.empty(); ++attempt) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    for (const auto& entry : std::filesystem::directory_iterator(partialDirectory)) {
      const auto candidate = entry.path() / "raw.partial.json";
      if (std::filesystem::is_regular_file(candidate)) partialFile = candidate;
    }
  }
  check(!partialFile.empty(), "Host release discarded an incomplete raw window");
  std::ifstream partialInput(partialFile, std::ios::binary);
  const auto partial = nlohmann::json::parse(partialInput);
  check(partial.at("callback_count").get<std::size_t>() == 40 &&
        partial.at("schedule_valid") == false,
        "Host release included setup rows or lost the 40-callback window");

  const auto destructionDirectory = base.string() + "-destroy";
  std::filesystem::create_directories(destructionDirectory);
#if defined(_WIN32)
  _putenv_s("TONE3000_A2_CAPTURE_DIR", destructionDirectory.c_str());
#else
  setenv("TONE3000_A2_CAPTURE_DIR", destructionDirectory.c_str(), 1);
#endif
  {
    Host destructionHost(createTone3000Clap);
#if defined(_WIN32)
    _putenv_s("TONE3000_A2_CAPTURE_DIR", "");
#else
    unsetenv("TONE3000_A2_CAPTURE_DIR");
#endif
    startObservedForResume(destructionHost, bytes, true);
    auto& destructionProcessor = static_cast<Processor&>(*destructionHost.processor());
    CaptureControlScope destructionScope{destructionProcessor};
    Access::suspendCaptureWorker(destructionProcessor, false);
    awaitArmed(destructionProcessor, "Destruction capture did not arm within 500 ms");
    for (int block = 0; block < 40; ++block) processHostBlock(destructionHost, 64);
  }
  std::filesystem::path destructionFile;
  for (const auto& entry : std::filesystem::directory_iterator(destructionDirectory)) {
    const auto candidate = entry.path() / "raw.partial.json";
    if (std::filesystem::is_regular_file(candidate)) destructionFile = candidate;
  }
  check(!destructionFile.empty(), "Destruction discarded a pending raw capture");
  std::ifstream destructionInput(destructionFile, std::ios::binary);
  const auto destruction = nlohmann::json::parse(destructionInput);
  check(destruction.at("callback_count").get<std::size_t>() == 40,
        "Destruction included setup rows or lost the 40-callback window");

  {
  const auto cancelledDirectory = base.string() + "-cancelled";
  std::filesystem::create_directories(cancelledDirectory);
#if defined(_WIN32)
  _putenv_s("TONE3000_A2_CAPTURE_DIR", cancelledDirectory.c_str());
#else
  setenv("TONE3000_A2_CAPTURE_DIR", cancelledDirectory.c_str(), 1);
#endif
  Host cancelledHost(createTone3000Au);
#if defined(_WIN32)
  _putenv_s("TONE3000_A2_CAPTURE_DIR", "");
#else
  unsetenv("TONE3000_A2_CAPTURE_DIR");
#endif
  startObservedForResume(cancelledHost, bytes);
  auto& cancelledProcessor = static_cast<Processor&>(*cancelledHost.processor());
  CaptureControlScope cancelledScope{cancelledProcessor};
  awaitArmed(cancelledProcessor, "Auto capture did not arm before cancellation control");
  Access::cancelCapture(cancelledProcessor); // Simulates an empty host-lifecycle cancellation.
  const auto retiredBy = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (Access::captureWorkerEnabled(cancelledProcessor) && std::chrono::steady_clock::now() < retiredBy)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  for (int block = 0; block < 128; ++block) processHostBlock(cancelledHost, 64);
  check(!Access::captureWorkerEnabled(cancelledProcessor) && !Access::captureArmed(cancelledProcessor) &&
        std::filesystem::is_empty(cancelledDirectory),
        "Cancelled empty one-window attempt rearmed or wrote a file");
  } // Retire this provider before the next case samples global slot occupancy.

  // An empty lifecycle cancellation terminates this one-window worker. The
  // next activation needs a new opt-in instance rather than a hidden rearm.
  for (const bool doRelease : {false, true}) {
    const auto lifecycleDirectory = base.string() + (doRelease ? "-empty-release" : "-empty-prepare");
    std::filesystem::create_directories(lifecycleDirectory);
#if defined(_WIN32)
    _putenv_s("TONE3000_A2_CAPTURE_DIR", lifecycleDirectory.c_str());
#else
    setenv("TONE3000_A2_CAPTURE_DIR", lifecycleDirectory.c_str(), 1);
#endif
    Host lifecycleHost(createTone3000Au);
#if defined(_WIN32)
    _putenv_s("TONE3000_A2_CAPTURE_DIR", "");
#else
    unsetenv("TONE3000_A2_CAPTURE_DIR");
#endif
    startObservedForResume(lifecycleHost, bytes, true);
    auto& lifecycleProcessor = static_cast<Processor&>(*lifecycleHost.processor());
    CaptureControlScope lifecycleScope{lifecycleProcessor};
    Access::suspendCaptureWorker(lifecycleProcessor, false);
    awaitArmed(lifecycleProcessor, "Empty lifecycle window did not arm");
    if (doRelease) lifecycleProcessor.release();
    lifecycleHost.prepare(48000, 128, 2, 2);
    slots.simulateNext = true;
    for (int i = 0; i < 4; ++i) processHostBlock(lifecycleHost, 64);
    Access::awaitIdle(lifecycleProcessor);
    check(Access::stage(lifecycleProcessor, 0).a2ProviderActive(),
          "No fresh A2 admission after empty lifecycle window");
    Access::observeCaptureDeliveryForTest(lifecycleProcessor, {.gpuBlocks = 1, .live = true});
    const auto retiredBy = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (Access::captureWorkerEnabled(lifecycleProcessor) && std::chrono::steady_clock::now() < retiredBy)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    for (int block = 0; block < 128; ++block) processHostBlock(lifecycleHost, 64);
    check(!Access::captureWorkerEnabled(lifecycleProcessor) && !Access::captureArmed(lifecycleProcessor) &&
          std::filesystem::is_empty(lifecycleDirectory),
          "Empty lifecycle one-window attempt rearmed behind a later activation");
  }
  checkQueuedReprepare(bytes, base);
  // A lifecycle-detached full window has one diagnostic disposition whether
  // queued before or after the worker's queue check, or drained by destruction.
  for (int ordering = 0; ordering < 3; ++ordering) {
    const auto directory = base.string() + "-full-lifecycle-" + std::to_string(ordering);
    std::filesystem::create_directories(directory);
    std::atomic<bool> barrierExpiredAfterDestruction{false};
    {
      setenv("TONE3000_A2_CAPTURE_DIR", directory.c_str(), 1);
      Host host(createTone3000Vst3);
      unsetenv("TONE3000_A2_CAPTURE_DIR");
      startObservedForResume(host, bytes, true, false);
      auto& processor = static_cast<Processor&>(*host.processor());
      CaptureControlScope scope{processor};
      Access::captureBarrierObserver(processor, barrierExpiredAfterDestruction);
      Access::pauseCaptureWorkerLoop(processor, 2);
      Access::observeCaptureDeliveryForTest(processor, {.gpuBlocks = 1, .live = true});
      Access::suspendCaptureWorker(processor, false);
      awaitArmed(processor, "full lifecycle control did not arm");
      awaitWorkerLoopBarrier(processor, "full lifecycle worker missed its pre-snapshot barrier");
      const auto owned = Access::captureOwnedTicket(processor);
      check(owned && !Access::takeAutomaticWithTicketForTest(processor, owned + 1),
          "automatic worker collected a window with a foreign ticket");
      check(!processor.takeA2Capture(true),
            "public manual take detached an automatic worker capture");
      check(!processor.armA2Capture(1),
            "public manual arm acquired automatic worker ownership");
      Access::captureHealthyDelivery(processor, true);
      if (ordering != 0) {
        Access::captureAfterQueuePause(processor, true);
        Access::pauseCaptureWorkerLoop(processor, 0);
        const auto pausedBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
        while (!Access::captureAfterQueueReached(processor) &&
               std::chrono::steady_clock::now() < pausedBy)
          std::this_thread::sleep_for(std::chrono::milliseconds(5));
        check(Access::captureAfterQueueReached(processor), "full lifecycle worker missed queue checkpoint");
      }
      for (int block = 0; block < 512; ++block) processHostBlock(host, 64);
      if (ordering != 2) {
        host.release();
        if (ordering == 1) Access::captureAfterQueuePause(processor, false);
        else Access::pauseCaptureWorkerLoop(processor, 0);
      } else {
        Access::suspendCaptureWorker(processor, true);
        scope.preserveSuspensionForShutdown = true;
      }
      scope.release();
    }
    std::vector<std::filesystem::path> files;
    const auto writtenBy = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    do {
      files.clear();
      for (const auto& entry : std::filesystem::recursive_directory_iterator(directory))
        if (entry.is_regular_file()) files.push_back(entry.path());
      if (!files.empty()) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    } while (std::chrono::steady_clock::now() < writtenBy);
    check(files.size() == 1 && files.front().filename() == "raw.failed.json",
          "healthy lifecycle-detached full window changed filename with queue ordering");
    std::ifstream input(files.front(), std::ios::binary);
    const auto raw = nlohmann::json::parse(input);
    check(raw.at("callback_count") == 512 && raw.at("callbacks").size() == 512,
          "lifecycle-disposed full window lost or duplicated rows");
    check(!barrierExpiredAfterDestruction.load(std::memory_order_acquire),
          "full lifecycle barrier expired during queueing or destruction");
  }
  checkCaptureModeIsolation(bytes, base);
#if !defined(_WIN32)
  {
  const auto swapDirectory = base.string() + "-swap";
  const auto movedDirectory = base.string() + "-swap-moved";
  const auto decoyDirectory = base.string() + "-decoy";
  std::filesystem::create_directories(swapDirectory);
  std::filesystem::create_directories(decoyDirectory);
  setenv("TONE3000_A2_CAPTURE_DIR", swapDirectory.c_str(), 1);
  Host swappedHost(createTone3000Vst3);
  unsetenv("TONE3000_A2_CAPTURE_DIR");
  std::filesystem::rename(swapDirectory, movedDirectory);
  std::filesystem::create_directory_symlink(decoyDirectory, swapDirectory);
  startObservedForResume(swappedHost, bytes, false, true, false);
  awaitArmed(static_cast<Processor&>(*swappedHost.processor()),
             "Directory-swap worker did not arm after synthetic live delivery");
  std::filesystem::path movedFile;
  for (int block = 0; block < 2048 && movedFile.empty(); ++block) {
    processHostBlock(swappedHost, 64);
    if (block % 32 == 31) {
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
      for (const auto& entry : std::filesystem::directory_iterator(movedDirectory)) {
        const auto candidate = entry.path() / "raw.failed.json";
        if (std::filesystem::is_regular_file(candidate)) movedFile = candidate;
      }
    }
  }
  check(!movedFile.empty() && std::filesystem::is_empty(decoyDirectory),
        "Capture followed a replaced directory pathname");
  std::filesystem::remove(swapDirectory);
  }
  const auto selectedForFault = t3k::importA2Model(bytes, 0.0);
  check(bool(selectedForFault), "Missing fixture identity for allocation control");
  const auto modelIdForFault = t3k::a2TierId(*selectedForFault);
  const std::string digestForFault(64, 'a');
  std::string idProbe, digestProbe;
  observeNextCaptureAllocationPhase = 5;
  idProbe = std::string_view(modelIdForFault);
  observeNextCaptureAllocationPhase = 6;
  digestProbe = std::string_view(digestForFault);
  const auto modelIdAllocation = observedCaptureAllocationSizes[5].load(std::memory_order_relaxed);
  const auto digestAllocation = observedCaptureAllocationSizes[6].load(std::memory_order_relaxed);
  constexpr std::string_view calibrationForFault = "Mac17,7-26C62-lite.json";
  check(idProbe == modelIdForFault && digestProbe == digestForFault &&
        modelIdAllocation >= modelIdForFault.size() + 1 &&
        digestAllocation >= digestForFault.size() + 1 &&
        modelIdAllocation != digestAllocation &&
        modelIdAllocation < sizeof(Processor::A2Capture) &&
        digestAllocation < sizeof(Processor::A2Capture),
        "The two string assignment allocations are not distinguishable from A2Capture");
  const auto identityStringSite = [&](int phase, std::size_t size) {
    return phase == 5 ? size == modelIdAllocation :
           phase == 6 ? size == digestAllocation : false;
  };
  check(!identityStringSite(5, sizeof(Processor::A2Capture)) &&
        !identityStringSite(6, sizeof(Processor::A2Capture)) &&
        !identityStringSite(5, digestAllocation) &&
        !identityStringSite(6, modelIdAllocation),
        "Identity allocation control accepted A2Capture or swapped string sites");
  // Plant a real extra allocation at each one-shot hook. The sweep's site
  // check must refuse the allocation it would consume before the intended
  // model string copy, rather than accepting a caught failure anywhere.
  const auto plantedAllocation = [&](int phase, std::size_t size) {
    failNextCaptureAllocationPhase = phase;
    bool caught = false;
    try {
      void* unexpected = ::operator new(size);
      ::operator delete(unexpected);
    } catch (const std::bad_alloc&) { caught = true; }
    check(caught && actualCaptureAllocationSizes[phase].load(std::memory_order_relaxed) == size &&
          !identityStringSite(phase, size),
          "Sweep accepted a planted allocation before the intended identity copy");
  };
  plantedAllocation(5, sizeof(Processor::A2Capture));
  plantedAllocation(6, sizeof(Processor::A2Capture));
  plantedAllocation(5, digestAllocation);
  plantedAllocation(6, modelIdAllocation);
  for (const int phase : {1, 2, 3, 4, 5, 6, 7}) {
    const auto directory = base.string() + "-fault-" + std::to_string(phase);
    std::filesystem::create_directories(directory);
    setenv("TONE3000_A2_CAPTURE_DIR", directory.c_str(), 1);
    const int beforeFailures = Access::actualCaptureAllocationFailures(phase);
    {
      Host faultHost(createTone3000Vst3);
      unsetenv("TONE3000_A2_CAPTURE_DIR");
      auto& processor = static_cast<Processor&>(*faultHost.processor());
      const int beforeCaught = Access::captureExportCaught(processor);
      Access::captureExportFault(processor, phase);
      startObservedForResume(faultHost, bytes, false, true, false);
      // Arm first for serializer faults. Identity faults (5/6) may instead
      // fire during armA2Capture, so either event ends this bounded wait.
      const auto armDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
      while (!Access::captureArmed(processor) && Access::pendingCaptureExportFault(processor) != 0 &&
             std::chrono::steady_clock::now() < armDeadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      check(Access::captureArmed(processor) || Access::pendingCaptureExportFault(processor) == 0,
            "format export fault never reached an armed window or the identity stage");
      if (Access::captureArmed(processor))
        for (int block = 0; block < 512; ++block) processHostBlock(faultHost, 64);
      const auto faultDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
      while (Access::pendingCaptureExportFault(processor) != 0 &&
             std::chrono::steady_clock::now() < faultDeadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      check(Access::pendingCaptureExportFault(processor) == 0,
            "Allocation failure checkpoint was not reached");
      for (int attempt = 0; attempt < 100 &&
           Access::captureExportCaught(processor) == beforeCaught; ++attempt)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      check(Access::captureExportCaught(processor) == beforeCaught + 1,
            "Worker did not acknowledge the caught allocation fault");
      for (int block = 0; block < 128; ++block) processHostBlock(faultHost, 64);
    }
    const auto failedSize = Access::actualCaptureAllocationSize(phase);
    const bool site = (phase != 5 || identityStringSite(5, failedSize)) &&
                      (phase != 6 || identityStringSite(6, failedSize)) &&
                      (phase != 7 || (failedSize >= calibrationForFault.size() + 1 && failedSize < 64));
    if (!site) std::cerr << "Capture allocation phase " << phase << " failed size " << failedSize
                         << ", expected " << (phase == 5 ? modelIdAllocation :
                                                 phase == 6 ? digestAllocation : calibrationForFault.size() + 1) << '\n';
    check(std::filesystem::is_empty(directory) &&
          Access::actualCaptureAllocationFailures(phase) ==
              beforeFailures + (phase == 5 || phase == 6 || phase == 7 ? 1 : 0) && site,
          "Allocation failure escaped worker containment or published after join");
    if (phase >= 5) std::cout << "capture allocation phase " << phase
                              << " failed size " << failedSize << ", catch acknowledged, joined\n";
  }
#endif
}

void resumeAfterIdle(Host& host, int frames = 64) {
  auto& p = static_cast<Processor&>(*host.processor());
  const auto starts = slots.starts;
  const auto before = p.gpuStatus();
  check(before.a2Refusal == "waiting_host_shape" && before.requested &&
        before.latencySamples == delay && !before.activeA2GpuStages &&
        t3k::describeGpuStatus(before).find("Waiting") != std::string::npos,
        "Parked stage did not explain its CPU reserve");
  slots.simulateNext = true;
  for (int i = 0; i < 3; ++i) {
    processHostBlock(host, frames);
    p.serviceA2Control();
    check(p.gpuStatus().a2Refusal == "waiting_host_shape" && slots.starts == starts,
          "A2 restarted before four new callbacks");
    const auto& stage = Access::stage(p, 0);
    check(stage.a2ReserveOnly() && !stage.startupPadding() && p.latency_samples() == delay,
          "Resume lost the delayed reserve");
    bool heard = false;
    for (int j = 0; j < frames; ++j) {
      const auto value = Access::output(stage)[j];
      check(std::isfinite(value) && std::abs(value) < .5f, "Spike at the first resumed quantum");
      heard |= std::abs(value) > 1e-5;
    }
    check(heard, "Silence at the first resumed quantum");
  }
  processHostBlock(host, frames);
  p.serviceA2Control();
  Access::awaitIdle(p);
  check(slots.starts == starts + 1 && Access::stage(p, 0).a2ProviderActive() &&
        Access::observation(p) && p.latency_samples() == delay, "Four callbacks did not restart A2");
  checkMatchingCallbacks(host, frames);
  const auto after = p.gpuStatus();
  check(after.a2Refusal.empty() && after.protectedCpuBlocks == before.protectedCpuBlocks &&
        !after.dropoutBlocks, "Restarted stage retained a stop or tripped protection");
}

void checkObservedIdleResume(const Bytes& bytes) {
  check(!slots.live, "Leaked slot before idle resume");
  Host host(makeObservedProcessor);
  auto& p = static_cast<Processor&>(*host.processor());
  startObservedForResume(host, bytes);
  const auto token = Access::observation(p);
  for (int round = 0; round < 4; ++round) {
    const auto starts = slots.starts;
    const auto stops = slots.stops;
    {
      Access::Read held(p);
      check(!Access::simulateGap(p, std::chrono::milliseconds(800)) && slots.live == 1,
            "Parking started while an existing audio reader held the rig");
    }
    check(!Access::simulateIdle(p, false) && slots.live == 1 && slots.starts == starts,
          "A2 crossed the idle threshold early");
    check(Access::simulateIdle(p, true) && slots.stops == stops + 1 && !slots.live &&
          Access::stage(p, 0).a2ReserveOnly(), "A2 failed to release the idle provider");
    resumeAfterIdle(host);
    check(Access::observation(p) == token && slots.live == 1, "Resume lost its observation or lease");
  }
}

void checkObservedIdleFour(const Bytes& bytes) {
  std::array<std::unique_ptr<Host>, 4> hosts;
  for (auto& host : hosts) {
    host = std::make_unique<Host>(makeObservedProcessor);
    startObservedForResume(*host, bytes);
  }
  check(slots.live == 4, "Four independent A2 leases did not start");
  const auto starts = slots.starts;
  for (auto& host : hosts)
    check(Access::simulateIdle(static_cast<Processor&>(*host->processor()), true),
          "Independent A2 instance missed its idle threshold");
  check(!slots.live && slots.starts == starts, "Idle reserve retained or started a provider");
  for (auto& host : hosts) resumeAfterIdle(*host);
  check(slots.live == 4 && slots.starts == starts + 4, "Four independent leases did not restart");
}

void checkObservedIdleStopModes(const Bytes& bytes) {
  enum class Stop { offline, size, early, lateControl };
  for (const auto stop : {Stop::offline, Stop::size, Stop::early, Stop::lateControl}) {
    Host host(makeObservedProcessor);
    auto& p = static_cast<Processor&>(*host.processor());
    startObservedForResume(host, bytes);
    if (stop == Stop::early) {
      p.setA2CallbackClockForTest(300'000'000ULL, 0);
      processHostBlock(host, 64);
      p.setA2CallbackClockForTest(300'000'001ULL, 0);
    }
    if (stop == Stop::lateControl) Access::pace(p, 480000);
    processHostBlock(host, stop == Stop::size ? 32 : 64, stop == Stop::offline);
    const auto status = p.gpuStatus();
    check(!Access::stage(p, 0).a2ProviderActive() &&
          status.a2Refusal == (stop == Stop::early ? "early_callback" : "delivery_stopped"),
          "Stop-mode fixture did not stop A2 delivery");
    if (stop == Stop::lateControl) {
      // Control missed the entire pause. Continue playing without a
      // second gap until the shadow has handed over to the reserve.
      p.serviceA2Control();
      check(slots.live == 1, "Replaced a reserve before its history was complete");
      auto held = Access::holdControl(p);
      for (int i = 0; i < 120; ++i) processHostBlock(host, 64);
      held.unlock();
      p.serviceA2Control();
      check(!slots.live, "A resumed host needed a second pause to release the stopped lease");
    } else {
      check(Access::simulateIdle(p, true) && !slots.live, "Stopped A2 did not release its lease");
    }
    resumeAfterIdle(host, stop == Stop::size ? 32 : 64);
  }
}

enum class ThirdStop { park, toggle, tier };

void checkObservedIdleLateLimit(const Bytes& bytes, ThirdStop third) {
  Host host(makeObservedProcessor);
  auto& p = static_cast<Processor&>(*host.processor());
  startObservedForResume(host, bytes);
  const auto expectedStarts = slots.starts + 2, expectedAttempts = slots.attempts + 2;
  // Leaving the GPU gives its delay back. Nothing can start on it again
  // before the next preparation, so coming back must not add the delay.
  const int kept = third == ThirdStop::toggle ? 0 : delay;
  for (int i = 1; i <= 3; ++i) {
    // Make the edit the first control operation to see the third miss.
    if (i == 3 && third != ThirdStop::park) Access::stopObservation(p);
    Access::missDeadline(Access::stage(p, 0));
    processHostBlock(host, 64);
    if (i == 3 && third != ThirdStop::park) {
      check(Access::observation(p) && slots.live == 1, "Missing confirmed source before late edit");
      if (third == ThirdStop::toggle) {
        p.setGpuRequested(false);
        p.setGpuRequested(true);
      } else {
        check(p.setBlockTier(p.catalogReplaceTarget(0).value(), p.restoreGeneration(), true),
              "Late tier edit failed");
      }
      check(!slots.live && Access::stage(p, 0).a2ReserveOnly() == (kept != 0) &&
            Access::stage(p, 0).latencySamples() == kept && slots.starts == expectedStarts && slots.attempts == expectedAttempts,
            "An edit admitted a provider before the third late park");
      break;
    }
    check(!Access::simulateGap(p, std::chrono::milliseconds(400)) && slots.live == 1,
          "Short pause reset a late stop");
    if (i == 1 && third == ThirdStop::park) {
      Access::setParkPublishHook(p, [](void* context) {
        processHostBlock(*static_cast<Host*>(context), 64);
      }, &host);
      const bool parked = Access::simulateIdle(p, true);
      Access::setParkPublishHook(p, nullptr, nullptr);
      check(!parked && slots.live == 1 && Access::lateStops(p) == 1,
            "Vetoed park lost or duplicated the first deadline stop");
    }
    check(Access::simulateGap(p, std::chrono::milliseconds(i == 1 ? 600 : 5000)) &&
          !slots.live && !p.gpuStatus().dropoutBlocks, "Late provider did not return its lease");
    if (i < 3) resumeAfterIdle(host);
  }
  for (int i = 0; i < 10; ++i) {
    processHostBlock(host, 64);
    p.serviceA2Control();
  }
  check(!Access::simulateGap(p, std::chrono::seconds(10)) && Access::lateStops(p) == 3 &&
        slots.starts == expectedStarts && slots.attempts == expectedAttempts &&
        p.gpuStatus().a2Refusal == "deadline_limit" && p.latency_samples() == kept,
        "Repeated late blocks escaped CPU protection");
  p.setGpuRequested(false);
  p.setGpuRequested(true);
  check(!slots.live && slots.starts == expectedStarts && slots.attempts == expectedAttempts && !p.latency_samples(),
        "GPU toggle reset the deadline guard or added a delay");
  host.prepare(48000, 128, 2, 2);
  slots.simulateNext = true;
  for (int i = 0; i < 4; ++i) processHostBlock(host, 64);
  Access::awaitIdle(p);
  check(!Access::lateStops(p) && slots.live == 1 && slots.starts == expectedStarts + 1 &&
        Access::stage(p, 0).a2ProviderActive() && p.latency_samples() == delay,
        "Fresh prepare did not restore eligibility");
}

// The outgoing reader can report the third late block after the edit has
// already published a new provider. That provider then has to give way to the
// reserve and to stay on the CPU, without waiting for a pause.
enum class LateEdit { once, twice, faulted, inFlight };

void checkLateLimitAfterEdit(const Bytes& bytes, LateEdit how) {
  Host host(makeObservedProcessor);
  auto& p = static_cast<Processor&>(*host.processor());
  startObservedForResume(host, bytes);
  for (int i = 0; i < 2; ++i) {
    Access::missDeadline(Access::stage(p, 0));
    processHostBlock(host, 64);
    check(Access::simulateGap(p, std::chrono::milliseconds(600)), "Late provider did not return its lease");
    resumeAfterIdle(host);
  }
  Access::stopObservation(p);
  auto& outgoing = Access::stage(p, 0);
  {
    Access::Read reader(p);
    slots.simulateNext = true;
    check(p.setBlockTier(p.catalogReplaceTarget(0).value(), p.restoreGeneration(), true), "Tier edit refused");
    check(&Access::stage(p, 0) != &outgoing && Access::stage(p, 0).a2ProviderActive() && Access::lateStops(p) == 2,
          "The edit did not start a provider while an old reader was left");
    if (how == LateEdit::twice) {
      auto settings = p.blockSettings(0).value();
      settings.mix = .5f;
      check(p.setBlockSettings(0, settings) && Access::stage(p, 0).a2ProviderActive(), "Second edit lost the provider");
    }
    // A provider that is already broken still has to return its slot.
    if (how == LateEdit::faulted) Access::setProviderActive(Access::stage(p, 0), false);
    if (how == LateEdit::inFlight) Access::missDeadlineAtStop(outgoing);
    else Access::missDeadline(outgoing);
  }
  p.serviceA2Control();
  check(Access::lateStops(p) == 3, "The third late block of the old reader was not counted");
  processHostBlock(host, 64);
  check(!Access::stage(p, 0).a2ProviderActive(), "A provider kept playing after the third late block");
  const auto starts = slots.starts;
  for (int i = 0; i < 160 && slots.live; ++i) {
    processHostBlock(host, 64);
    p.serviceA2Control();
  }
  check(!slots.live && Access::stage(p, 0).a2ReserveOnly() && p.gpuStatus().a2Refusal == "deadline_limit",
        "The provider did not return its slot at the late limit");
  for (int i = 0; i < 10; ++i) {
    processHostBlock(host, 64);
    p.serviceA2Control();
  }
  check(!Access::simulateGap(p, std::chrono::seconds(10)) && slots.starts == starts &&
        !p.gpuStatus().dropoutBlocks && p.latency_samples() == delay, "GPU audio came back before the next prepare");
}

// A rig in which the first stage has been late. Every further test edits it.
struct LateRig {
  Host host{makeObservedProcessor};
  Processor& p = static_cast<Processor&>(*host.processor());
  LateRig(const Bytes& bytes, int models, unsigned late) {
    check(!slots.live, "Leaked slot before an edit near the late limit");
    slots.simulateAll = true;
    for (int i = 0; i < models; ++i) p.loadCatalogAsset(bytes, true, true);
    p.setGpuRequested(true);
    prepare();
    const unsigned live = std::min(models, 4);
    for (unsigned i = 1; i <= late; ++i) {
      check(slots.live == live, "Missing providers before a late block");
      Access::missDeadline(Access::stage(p, 0));
      play(1);
      check(Access::simulateGap(p, std::chrono::milliseconds(600)) && Access::lateStops(p) == i && !slots.live,
            "A pause did not count the late block");
      start();
    }
    Access::stopObservation(p);
    check(p.latency_samples() == static_cast<int>(live) * delay, "A late block changed the delay");
  }
  ~LateRig() { slots.simulateAll = false; }
  void play(int callbacks) { for (int i = 0; i < callbacks; ++i) processHostBlock(host, 64); }
  void start() {
    play(4);
    p.serviceA2Control();
    Access::awaitIdle(p);
    play(200);
  }
  void prepare() {
    host.prepare(48000, 128, 2, 2);
    start();
  }
};

// The late limit closes the GPU until the next preparation. An edit must not
// add a delay for a stage which can no longer start there.
void checkEditsAtLateLimit(const Bytes& bytes, const std::filesystem::path& preset) {
  std::vector<uint8_t> two;
  check(!std::filesystem::exists(preset), "Supply a new path for the late-limit preset");
  {
    Host source(makeObservedProcessor);
    auto& p = static_cast<Processor&>(*source.processor());
    for (int i = 0; i < 2; ++i) p.loadCatalogAsset(bytes, true, true);
    p.setGpuRequested(true);
    two = p.serialize_plugin_state();
    p.savePreset(preset);
  }
  const auto enable = [](Processor& p, std::size_t index, bool enabled) {
    auto settings = p.blockSettings(index).value();
    settings.enabled = enabled;
    check(p.setBlockSettings(index, settings), "Bypass refused");
  };
  const auto high = [](Processor& p, bool full) {
    check(p.setBlockTier(p.catalogReplaceTarget(0).value(), p.restoreGeneration(), full), "Tier edit refused");
  };
  struct Case {
    const char* name;
    int models, delayed; // stages with a delay after the edit
    std::function<void(Processor&)> edit;
  };
  const Case cases[] = {
      {"append", 1, 1, [&](Processor& p) { p.loadCatalogAsset(bytes, true, true); }},
      {"replace", 1, 1, [&](Processor& p) { p.loadCatalogAsset(bytes, true, false, p.catalogReplaceTarget(0)); }},
      {"tier", 1, 1, [&](Processor& p) { high(p, true); }},
      {"remove", 5, 3, [&](Processor& p) { check(p.removeBlock(1), "Removal refused"); }},
      {"bypass", 5, 3, [&](Processor& p) { enable(p, 1, false); }},
      {"re-enable", 2, 1, [&](Processor& p) { enable(p, 1, false); enable(p, 1, true); }},
      {"undo removal", 2, 1, [&](Processor& p) { check(p.removeBlock(1) && p.undoChain(), "Undo refused"); }},
      {"undo removal of five", 5, 3, [&](Processor& p) {
         auto* const fifth = &Access::stage(p, 4);
         check(p.removeBlock(1) && p.undoChain() && &Access::stage(p, 4) == fifth, "Undo replaced the undelayed fifth");
       }},
      {"undo beside a CPU stage", 1, 1, [&](Processor& p) {
         // The same model without a delay comes first and must not take over
         // the position of the stage whose tier the undo changes.
         p.loadCatalogAsset(bytes, true, true);
         check(p.moveBlock(1, 0), "Move refused");
         auto* const cpu = &Access::stage(p, 0);
         check(p.setBlockTier(p.catalogReplaceTarget(1).value(), p.restoreGeneration(), true) && p.undoChain() &&
               &Access::stage(p, 0) == cpu && !cpu->latencySamples(), "Undo delayed a playing CPU stage");
       }},
      {"redo append", 1, 1, [&](Processor& p) {
         p.loadCatalogAsset(bytes, true, true);
         check(p.undoChain() && p.redoChain(), "Redo refused");
       }},
      {"undo tier", 2, 2, [&](Processor& p) { high(p, true); check(p.undoChain(), "Undo refused"); }},
      {"toggle", 2, 0, [&](Processor& p) { p.setGpuRequested(false); p.setGpuRequested(true); }},
      {"clear and undo", 2, 0, [&](Processor& p) { p.clearBlocks(); check(p.undoChain(), "Undo refused"); }},
      {"preset", 1, 1, [&](Processor& p) { p.loadPreset(preset); }},
      {"state", 1, 1, [&](Processor& p) { check(p.deserialize_plugin_state(two), "Restore refused"); }},
      {"move", 5, 4, [&](Processor& p) { check(p.moveBlock(4, 0), "Move refused"); }},
  };
  unsigned failures = 0;
  for (const auto& test : cases) {
    LateRig rig(bytes, test.models, 3);
    auto& p = rig.p;
    const auto starts = slots.starts, attempts = slots.attempts;
    test.edit(p);
    int delayed = 0;
    for (std::size_t i = 0; i < p.blockCount(); ++i)
      delayed += p.blockSettings(i)->enabled && Access::stage(p, i).latencySamples() > 0;
    const auto status = p.gpuStatus();
    rig.start();
    const bool ok = delayed == test.delayed && p.latency_samples() == test.delayed * delay &&
                    status.latencySamples == test.delayed * delay && slots.starts == starts &&
                    slots.attempts == attempts && !slots.live && status.a2Refusal == "deadline_limit" &&
                    status.problem == t3k::explainA2Gpu("deadline_limit").detail && !status.dropoutBlocks;
    std::cout << "a2_late_limit_edit=\"" << test.name << "\" delayed=" << delayed << " latency="
              << p.latency_samples() << " status=" << status.a2Refusal << (ok ? "" : " WRONG") << '\n';
    failures += !ok;
    // The next preparation opens the GPU for up to four stages again.
    rig.prepare();
    int enabled = 0;
    for (std::size_t i = 0; i < p.blockCount(); ++i) enabled += p.blockSettings(i)->enabled;
    enabled = std::min(enabled, 4);
    check(!Access::lateStops(p) && slots.live == static_cast<unsigned>(enabled) &&
          p.latency_samples() == enabled * delay && p.gpuStatus().a2Refusal != "deadline_limit",
          "A new preparation after the late limit did not give the GPU delay back");
  }
  std::filesystem::remove(preset);
  check(!failures, "An edit at the late limit changed the delay in the wrong way");
}

// The third late block arrives at one point of an edit. Known before the edit
// begins, it closes the edit's new delays. Later it only prevents a start, and
// the edit keeps the delays that it planned until the next preparation.
void checkLateLimitDuringEdit(const Bytes& bytes, const std::filesystem::path& preset) {
  enum class Late { before, firstStart, secondStart, measuring, published };
  constexpr const char* names[]{"before", "first start", "second start", "measuring", "published"};
  const auto run = [&](const char* name, LateRig& rig, std::size_t late, Late when, const std::function<void()>& edit,
                       std::vector<int> expected) {
    auto& p = rig.p;
    const auto miss = [&] {
      Access::missDeadline(Access::stage(p, late));
      rig.play(1);
    };
    bool hit = false;
    const auto hook = [&] { hit = true; miss(); };
    if (when == Late::before) hook();
    if (when == Late::firstStart) slots.duringStart = hook;
    if (when == Late::secondStart) slots.duringStart = [&] { slots.duringStart = hook; };
    if (when == Late::measuring) slots.duringMeasure = hook;
    check(Access::lateStops(p) == 2, "The third late block was counted too early");
    edit();
    if (when == Late::published) hook();
    slots.duringStart = slots.duringMeasure = {};
    const auto starts = slots.starts;
    Access::simulateGap(p, std::chrono::milliseconds(600));
    rig.start();
    std::vector<int> delays;
    int total = 0;
    for (std::size_t i = 0; i < p.blockCount(); ++i) {
      delays.push_back(Access::stage(p, i).latencySamples());
      total += delays.back();
    }
    const auto status = p.gpuStatus();
    std::cout << "a2_late_during_edit=\"" << name << "\" when=\"" << names[static_cast<int>(when)] << "\" delays=";
    for (const int value : delays) std::cout << value << ',';
    std::cout << " status=" << status.a2Refusal << '\n';
    check(hit && Access::lateStops(p) == 3 && delays == expected && p.latency_samples() == total,
          "A late block during an edit changed the planned delays");
    // Only the healthy stages of the rig of five were playing before the edit.
    for (std::size_t i = 0; i < p.blockCount(); ++i)
      check(!Access::stage(p, i).a2ProviderActive() || (p.blockCount() == 4 && (i == 1 || i == 2)),
            "A stream from the edit played on after the late limit");
    check(slots.starts == starts && status.a2Refusal == "deadline_limit" && !status.dropoutBlocks, "A stage started after the late limit");
    rig.prepare();
    check(!Access::lateStops(p) && slots.live == std::min<std::size_t>(p.blockCount(), 4),
          "A new preparation did not open the GPU again");
  };
  for (const bool newFirst : {false, true}) {
    check(!std::filesystem::exists(preset), "Supply a new path for the late-limit preset");
    {
      Host source(makeObservedProcessor);
      auto& p = static_cast<Processor&>(*source.processor());
      for (int i = 0; i < 2; ++i) p.loadCatalogAsset(bytes, true, true);
      check(p.setBlockTier(p.catalogReplaceTarget(newFirst).value(), p.restoreGeneration(), true), "Tier edit refused");
      p.setGpuRequested(true);
      p.savePreset(preset);
    }
    // The preset changes the tier of the playing stage and adds one before or
    // after it, so either of them can be prepared first.
    for (const auto when : {Late::before, Late::firstStart, Late::secondStart, Late::published}) {
      LateRig rig(bytes, newFirst ? 2 : 1, 2);
      if (newFirst) {
        auto settings = rig.p.blockSettings(0).value();
        settings.enabled = false;
        check(rig.p.setBlockSettings(0, settings), "Bypass refused");
        rig.start();
      }
      const std::vector<int> expected = when != Late::before ? std::vector{delay, delay}
          : newFirst ? std::vector{0, delay} : std::vector{delay, 0};
      run(newFirst ? "preset, new stage first" : "preset, playing stage first", rig, newFirst, when,
          [&] { rig.p.loadPreset(preset); }, expected);
    }
    std::filesystem::remove(preset);
  }
  for (const auto when : {Late::before, Late::firstStart, Late::measuring, Late::published}) {
    LateRig rig(bytes, 1, 2);
    run("append", rig, 0, when, [&] { rig.p.loadCatalogAsset(bytes, true, true); },
        {delay, when == Late::before ? 0 : delay});
  }
  {
    // The host size is not confirmed, so the stage waits instead of starting.
    LateRig rig(bytes, 1, 2);
    run("append without a host size", rig, 0, Late::measuring, [&] {
      processHostBlock(rig.host, 100);
      rig.p.loadCatalogAsset(bytes, true, true);
    }, {delay, delay});
  }
  for (const auto when : {Late::before, Late::measuring, Late::published}) {
    LateRig rig(bytes, 5, 2);
    auto* const fifth = &Access::stage(rig.p, 4);
    run("remove one of five", rig, 0, when, [&] {
      check(rig.p.removeBlock(1), "Removal refused");
      check((&Access::stage(rig.p, 3) == fifth) == (when == Late::before),
            "The released position did not follow the state at the start of the edit");
    }, {delay, delay, delay, when == Late::before ? 0 : delay});
  }
  {
    // The last provider is still being replaced, but a pause cannot help.
    LateRig rig(bytes, 1, 2);
    Access::missDeadline(Access::stage(rig.p, 0));
    rig.play(1);
    check(rig.p.gpuStatus().a2Refusal != "deadline_limit", "The limit was reported before the third late block");
    rig.p.serviceA2Control();
    check(slots.live == 1 && rig.p.gpuStatus().a2Refusal == "deadline_limit",
          "The status still offered a retry after the third late block");
  }
}

// The editor offers the GPU switch while the GPU is off only if a stage could
// use it. The late limit must not take that away before the next preparation.
void checkSwitchAtLateLimit(const Bytes& bytes) {
  for (const int models : {1, 5}) {
    LateRig rig(bytes, models, 3);
    auto& p = rig.p;
    // Leave only the fifth model, which never had a delay or a measurement.
    for (int i = 1; i < models; ++i) check(p.removeBlock(0), "Removal refused");
    const auto starts = slots.starts;
    for (int i = 0; i < 3; ++i) {
      p.setGpuRequested(false);
      const auto off = p.gpuStatus();
      check(off.available && !off.requested && !p.latency_samples(), "The GPU switch was disabled at the late limit");
      p.setGpuRequested(true);
      const auto on = p.gpuStatus();
      check(on.requested && on.a2Refusal == "deadline_limit" && !p.latency_samples() && slots.starts == starts,
            "Switching the GPU on at the late limit added a delay or a start");
    }
    rig.prepare();
    check(slots.live == 1 && p.latency_samples() == delay, "The saved GPU choice was lost");
  }
}

// Undo at the late limit must not restart a model that plays without a delay,
// neither for the delay it had once nor for one that another model gives up.
void checkUndoAtLateLimit(const Bytes& bytes) {
  const auto third = [](LateRig& rig) {
    Access::missDeadline(Access::stage(rig.p, 0));
    rig.play(1);
    check(Access::simulateGap(rig.p, std::chrono::milliseconds(600)) && Access::lateStops(rig.p) == 3,
          "Missing third late block");
    rig.start();
  };
  {
    LateRig rig(bytes, 2, 3);
    auto& p = rig.p;
    auto first = p.blockSettings(0).value(), second = p.blockSettings(1).value();
    first.mix = .5f;
    check(p.setBlockSettings(0, first), "Mix edit refused");
    second.enabled = false;
    check(p.setBlockSettings(1, second) && p.undoChain() && p.latency_samples() == delay,
          "Undoing a bypass added a delay at the late limit");
    rig.play(20);
    auto* const cpu = &Access::stage(p, 1);
    check(p.undoChain() && &Access::stage(p, 1) == cpu && !cpu->latencySamples() && p.latency_samples() == delay,
          "Undoing another edit restarted a playing CPU stage for its former delay");
  }
  {
    LateRig rig(bytes, 5, 2);
    auto& p = rig.p;
    check(p.removeBlock(1), "Removal refused");
    rig.start();
    check(slots.live == 4 && p.latency_samples() == 4 * delay, "The fifth model did not use the released position");
    third(rig);
    check(p.undoChain() && p.latency_samples() == 4 * delay && !Access::stage(p, 1).latencySamples(),
          "Undoing a removal added a fifth delay");
    rig.play(20);
    auto* const cpu = &Access::stage(p, 1);
    check(p.undoChain() && p.blockCount() == 4 && &Access::stage(p, 1) == cpu && !cpu->latencySamples() &&
          p.latency_samples() == 3 * delay, "Undoing an append gave its delay to a playing CPU stage");
  }
}

// A fifth model plays without a delay. It has to go on from the same history
// when the late limit makes a released position useless.
void checkFifthPlaysOnAtLateLimit(const Bytes& bytes) {
  LateRig rig(bytes, 5, 3);
  auto& p = rig.p;
  auto* const fifth = &Access::stage(p, 4);
  const auto root = t3k::fixtures::Json::parse(bytes);
  auto reference = nam::get_dsp(root.at("config").at("submodels").at(0).at("model"));
  reference->ResetAndPrewarm(48000, 128);
  std::array<NAM_SAMPLE, 64> due{}, expected{};
  NAM_SAMPLE* in[]{due.data()};
  NAM_SAMPLE* out[]{expected.data()};
  const auto compare = [&](int callbacks, std::size_t index, bool strict) {
    for (int i = 0; i < callbacks; ++i) {
      rig.play(1);
      auto& stage = Access::stage(p, index);
      std::copy_n(stage.input(), 64, due.begin());
      reference->process(in, out, 64);
      float peak = 0;
      for (int j = 0; strict && j < 64; ++j) {
        check(std::abs(Access::output(stage)[j] - expected[j]) < 1e-5, "The fifth model restarted or lost audio");
        peak = std::max(peak, static_cast<float>(std::abs(Access::output(stage)[j])));
      }
      check(!strict || peak > 1e-5f, "The fifth model fell silent");
    }
  };
  compare(2 * Access::historyBlocks + 4, 4, false);
  compare(20, 4, true);
  check(p.removeBlock(1) && &Access::stage(p, 3) == fifth && !fifth->latencySamples() &&
        p.latency_samples() == 3 * delay, "A released position replaced the playing fifth model");
  compare(200, 3, true);
}

// Below the limit both edits still take a delay and start a provider.
void checkEditsBelowLateLimit(const Bytes& bytes) {
  for (const unsigned late : {0u, 1u, 2u}) {
    {
      LateRig rig(bytes, 1, late);
      auto& p = rig.p;
      const auto starts = slots.starts;
      const auto before = Access::submitted(Access::stage(p, 0));
      p.loadCatalogAsset(bytes, true, true);
      rig.start();
      const auto first = Access::submitted(Access::stage(p, 0)) - before;
      const auto second = Access::submitted(Access::stage(p, 1));
      std::cout << "a2_below_late_limit late=" << late << " append latency=" << p.latency_samples()
                << " starts=" << slots.starts - starts << " submitted=" << first << '/' << second << '\n';
      check(p.latency_samples() == 2 * delay && slots.starts == starts + 1 && slots.live == 2 && first == 102 &&
            Access::liveEngine(Access::stage(p, 0)) && Access::liveEngine(Access::stage(p, 1)),
            "An append below the late limit lost its provider or its delay");
    }
    {
      LateRig rig(bytes, 5, late);
      auto& p = rig.p;
      const auto starts = slots.starts;
      const auto before = Access::submitted(Access::stage(p, 0));
      check(p.removeBlock(1), "Removal refused");
      rig.start();
      const auto first = Access::submitted(Access::stage(p, 0)) - before;
      std::cout << "a2_below_late_limit late=" << late << " remove latency=" << p.latency_samples()
                << " starts=" << slots.starts - starts << " submitted=" << first << '/'
                << Access::submitted(Access::stage(p, 3)) << '\n';
      check(p.latency_samples() == 4 * delay && slots.starts == starts + 1 && slots.live == 4 && first == 102,
            "A released position below the late limit was not used");
    }
  }
}

void checkObservedIdleProtection(const Bytes& bytes) {
  {
    Host host(makeObservedProcessor);
    auto& p = static_cast<Processor&>(*host.processor());
    startObservedForResume(host, bytes);
    const auto starts = slots.starts;
    Access::setProviderActive(Access::stage(p, 0), false);
    processHostBlock(host, 64, true);
    check(!Access::simulateIdle(p, true), "An offline callback hid a prior provider stop");
    for (int i = 0; i < 10; ++i) processHostBlock(host, 64);
    p.serviceA2Control();
    check(slots.starts == starts && !p.gpuStatus().activeA2GpuStages,
          "A provider fault was rearmed by a schedule stop");
  }
  for (const bool dropout : {false, true}) {
    Host host(makeObservedProcessor);
    auto& p = static_cast<Processor&>(*host.processor());
    startObservedForResume(host, bytes);
    if (dropout) Access::protection(p).dropouts.store(1);
    else Access::setProviderActive(Access::stage(p, 0), false);
    const auto starts = slots.starts;
    check(!Access::simulateIdle(p, true) && slots.starts == starts && !p.gpuStatus().activeA2GpuStages &&
          p.gpuStatus().dropoutBlocks == unsigned(dropout), "A real fault was retried after idle");
    p.release();
    check(!slots.live && slots.starts == slots.stops,
          "A faulted stage retained its lease after explicit release");
  }
}

// Force the real parkA2 path to stop between reserve preparation and
// publication. Always bound the gate, including on assertion failure.
struct ParkGate {
  std::promise<void> entered, proceed;
  bool timedOut = false;
  static void wait(void* ptr) {
    auto& gate = *static_cast<ParkGate*>(ptr);
    gate.entered.set_value();
    gate.timedOut = gate.proceed.get_future().wait_for(std::chrono::seconds(10)) !=
                    std::future_status::ready;
  }
};

// Exercise callbacks during replay, after the last pre-swap check and
// immediately after the swap. Audio must match uninterrupted playback.
void checkParkInterleaving(const Bytes& bytes) {
  using namespace std::chrono_literals;
  using Point = t3k::TestParkPoint;
  const auto render = [&](std::optional<Point> point) {
    ParkGate gate;
    Host host(makeObservedProcessor);
    auto& p = static_cast<Processor&>(*host.processor());
    startObservedForResume(host, bytes);
    std::vector<float> audio;
    const auto play = [&](int blocks) {
      for (int i = 0; i < blocks; ++i) {
        pulp::format::ProcessContext context{};
        context.num_samples = 64;
        processHostContext(host, 64, context, static_cast<int>(audio.size()), &audio);
      }
    };
    // One complete 6,400-sample wrap intentionally gives the same cursor.
    constexpr int wrap = Access::historyBlocks * t3k::GpuNam::blockSize / 64;
    constexpr int total = wrap + 4 + 120;
    play(wrap + 1);
    if (!point) {
      play(total);
      return audio;
    }
    auto park = std::async(std::launch::async, [&] {
      t3k::parkPointHook = [&](Point where) {
        if (where == *point) ParkGate::wait(&gate);
      };
      return Access::simulateGap(p, 1500ms);
    });
    check(gate.entered.get_future().wait_for(10s) == std::future_status::ready,
          "Missing idle interleaving point");
    const auto overlap = *point == Point::replay ? wrap : 1;
    Access::pace(p, 48000);
    play(overlap);
    gate.proceed.set_value();
    const auto parked = park.get();
    check(!gate.timedOut && parked == (*point == Point::published),
          "Idle publication ignored a competing callback");
    int advanced = overlap;
    if (!parked) {
      // Continue immediately. The losing side must preserve the running
      // reserve and return the stopped provider without another idle period.
      auto held = Access::holdControl(p);
      play(wrap + 2 - overlap);
      advanced = wrap + 2;
      held.unlock();
      p.serviceA2Control();
      check(!slots.live, "A losing publication retained a cold provider during playback");
    }
    const int fresh = parked ? 3 : 4;
    {
      auto held = Access::holdControl(p);
      slots.simulateNext = true;
      play(fresh);
    }
    Access::awaitIdle(p);
    play(total - advanced - fresh);
    check(Access::liveEngine(Access::stage(p, 0)) && !p.gpuStatus().dropoutBlocks &&
          p.latency_samples() == delay, "Interleaving lost sustained delivery");
    return audio;
  };
  const auto reference = render(std::nullopt);
  for (const auto point : {Point::replay, Point::claimed, Point::published}) {
    const auto resumed = render(point);
    check(std::ranges::equal(reference, resumed, [](float a, float b) { return std::abs(a - b) < 1e-6f; }),
          "Returning callback changed audio during idle publication");
  }
}

// The host comes back before control has seen the pause. The stopped provider
// has to go back without a second pause, but never while its shadow still
// fills the reserve. Everything the host hears must match playback without
// any stop.
enum class Return { none, missed, resized, stoppedBefore, secondSeen, secondMissed, racing, staggered };

std::vector<float> renderLiveReturn(const Bytes& bytes, std::size_t stages, Return how, std::size_t peers = 0) {
  check(!slots.live, "Leaked slot before a live return");
  std::vector<std::unique_ptr<Host>> others;
  for (std::size_t i = 0; i < peers; ++i) {
    others.push_back(std::make_unique<Host>(makeObservedProcessor));
    startObservedForResume(*others.back(), bytes);
    // Nobody plays the peers until the end, and a slow run is a real pause.
    Access::stopObservation(static_cast<Processor&>(*others.back()->processor()));
  }
  Host host(makeObservedProcessor);
  auto& p = static_cast<Processor&>(*host.processor());
  std::vector<float> audio;
  int frames = 64;
  // Counts in units of 64 frames, also after the host changed its buffer.
  const auto play = [&](int callbacks) {
    for (int i = 0; i < callbacks * (64 / frames); ++i) {
      pulp::format::ProcessContext context{};
      context.num_samples = frames;
      processHostContext(host, frames, context, static_cast<int>(audio.size()), &audio);
    }
  };
  // Both runs keep the control thread out except where the test lets it in.
  const auto service = [&](std::unique_lock<std::mutex>& held) {
    held.unlock();
    p.serviceA2Control();
    held.lock();
  };
  for (std::size_t i = 0; i < stages; ++i) p.loadCatalogAsset(bytes, true, true);
  p.setGpuRequested(true);
  host.prepare(48000, 128, 2, 2);
  slots.simulateAll = true;
  play(4);
  Access::awaitIdle(p);
  // 50 history blocks, the lead and every downstream delay, then half a block.
  const int settle = 2 * (Access::historyBlocks + static_cast<int>(stages) * delay / t3k::GpuNam::blockSize + 2) + 1;
  play(settle);
  for (std::size_t i = 0; i < stages; ++i)
    check(Access::liveEngine(Access::stage(p, i)) && Access::stage(p, i).a2ProviderActive(),
          "Missing live stage before the pause");
  check(slots.live == stages + peers, "Unexpected slots before the pause");
  const auto starts = slots.starts, stops = slots.stops;
  constexpr int total = 700;
  const auto end = audio.size() + total * 64;
  if (how == Return::none) {
    play(total);
    slots.simulateAll = false;
    return audio;
  }

  auto held = Access::holdControl(p);
  constexpr int shadow = 2 * Access::historyBlocks; // callbacks for the 50 shadow blocks
  int early = shadow;
  if (how == Return::stoppedBefore) {
    // An early callback alone never brings the GPU back. The next pause does,
    // and by then the reserve is already playing.
    Access::hasten(p, 64);
    for (int i = 0; i < 2 * shadow; ++i) {
      play(1);
      service(held);
      check(slots.stops == stops && slots.live == stages + peers, "A stop without a pause started a new provider");
    }
    check(Access::stage(p, 0).a2Status().reason == "early_callback", "The early callback did not stop delivery");
    early = 0;
  }
  Access::pace(p, 48000);
  // The first callback after the pause also has a new size, so it no longer
  // matches the shape that the stopped provider was started for.
  if (how == Return::resized) frames = 32;
  if (how == Return::secondSeen || how == Return::secondMissed) {
    play(shadow / 2);
    service(held);
    check(slots.live == stages + peers, "Replaced a reserve in the middle of its history");
    if (how == Return::secondSeen) {
      held.unlock();
      check(Access::simulateGap(p, std::chrono::milliseconds(600)) && slots.live == peers,
            "A second pause during the live handover kept the stopped provider");
      Access::pace(p, 48000);
      held.lock();
    } else {
      Access::pace(p, 48000);
      early -= shadow / 2;
    }
  }
  Access::FailingReserve* failing = nullptr;
  if (how == Return::staggered) {
    // The first stage hands over alone, because one lost shadow slice makes
    // the second one count its whole history again.
    play(shadow / 2);
    early -= shadow / 2;
    failing = &Access::failingReserve(Access::stage(p, 1));
    failing->fail = true;
  }
  if (how != Return::secondSeen) {
    // Offer control a turn after every single callback of the shadow phase.
    for (int i = 0; i < early; ++i) {
      play(1);
      service(held);
      check(slots.stops == stops && slots.live == stages + peers,
            "Replaced a reserve before its history was complete");
    }
    check(!failing || !failing->fail, "The shadow slice was not lost");
    struct Racing {
      decltype(play)& run;
      int calls = 0;
    } racing{play};
    if (how == Return::racing) {
      held.unlock();
      Access::setParkPublishHook(p, [](void* context) {
        auto& self = *static_cast<Racing*>(context);
        ++self.calls;
        self.run(1);
      }, &racing);
      held.lock();
    }
    int waited = 0;
    for (; slots.stops == stops && waited < 40; ++waited) {
      play(1);
      service(held);
    }
    check(slots.stops > stops && slots.starts == starts, "Continued playback did not return the stopped provider");
    if (how == Return::racing) {
      held.unlock();
      Access::setParkPublishHook(p, nullptr, nullptr);
      held.lock();
      check(racing.calls == 1, "A callback at the swap cancelled the live return");
    }
    if (how == Return::staggered) {
      check(slots.stops == stops + 1 && slots.live == stages - 1 + peers &&
            Access::stage(p, 0).a2ReserveOnly() && !Access::stage(p, 1).a2ReserveOnly(),
            "A stage was replaced before its own reserve was ready");
      check(!Access::stream(Access::stage(p, 1)).workerStops, "Releasing one stage stopped the worker of its playing sibling");
    } else {
      check(slots.stops == stops + stages && slots.live == peers, "A ready stage kept its stopped provider");
    }
  }
  for (std::size_t i = 0; i < (how == Return::staggered ? 1 : stages); ++i)
    check(!Access::stage(p, i).startupPadding() && Access::stage(p, i).a2ReserveOnly(),
          "A live return lost the running reserve");
  // Four callbacks later each stage has one new provider, with no pause.
  for (int i = 0; i < 3 * shadow && slots.starts < starts + stages; ++i) {
    play(1);
    service(held);
  }
  held.unlock();
  Access::awaitIdle(p);
  check(slots.starts == starts + stages && slots.stops == stops + stages && slots.live == stages + peers,
        "A live return did not start exactly one provider for each stage");
  play(static_cast<int>((end - audio.size()) / 64));
  const auto status = p.gpuStatus();
  for (std::size_t i = 0; i < stages; ++i)
    check(Access::liveEngine(Access::stage(p, i)) && Access::stage(p, i).a2ProviderActive(),
          "A stage stayed on the CPU after a live return");
  check(status.a2Refusal.empty() && !status.dropoutBlocks &&
        !Access::lateStops(p) && p.latency_samples() == static_cast<int>(stages) * delay,
        "A live return changed the delay, the status or the late count");
  for (auto& other : others) checkMatchingCallbacks(*other, 64);
  slots.simulateAll = false;
  return audio;
}

void checkLiveReturn(const Bytes& bytes) {
  for (const std::size_t stages : {1, 2}) {
    const auto reference = renderLiveReturn(bytes, stages, Return::none);
    for (const auto how : {Return::missed, Return::resized, Return::stoppedBefore, Return::secondSeen, Return::secondMissed, Return::racing, Return::staggered}) {
      if (how == Return::staggered && stages < 2) continue;
      const auto resumed = renderLiveReturn(bytes, stages, how, how == Return::missed ? 4 - stages : 0);
      check(std::ranges::equal(reference, resumed, [](float a, float b) { return std::abs(a - b) < 1e-6f; }),
            "A live return changed the audio");
    }
  }
}

void checkObservedIdleOverlap(const Bytes& bytes) {
  using namespace std::chrono_literals;
  checkParkInterleaving(bytes);
  for (int round = 0; round < 12; ++round) {
    // The gate outlives every possible owner of the hook, even on failure.
    ParkGate gate;
    Host host(makeObservedProcessor);
    auto& p = static_cast<Processor&>(*host.processor());
    startObservedForResume(host, bytes);
    const auto token = Access::observation(p);
    auto* original = &Access::stage(p, 0);
    const auto submitted = Access::submitted(*original);
    Access::setParkPublishHook(p, ParkGate::wait, &gate);
    auto park = std::async(std::launch::async, [&] { return Access::simulateIdle(p, true); });
    check(gate.entered.get_future().wait_for(10s) == std::future_status::ready,
          "Missing park publication");
    if (round < 8) {
      processHostBlock(host, 64);
      processHostBlock(host, 64);
      gate.proceed.set_value();
      const auto parked = park.get();
      Access::setParkPublishHook(p, nullptr, nullptr);
      check(!gate.timedOut && !parked && &Access::stage(p, 0) == original &&
            Access::observation(p) == token && slots.live == 1 && p.latency_samples() == delay &&
            Access::stage(p, 0).a2ProviderActive() && Access::submitted(*original) == submitted + 1,
            "A racing callback lost its original live provider");
      check(Access::simulateIdle(p, true) && !slots.live && Access::stage(p, 0).a2ReserveOnly(),
            "A subsequent pause lost its reserve");
      resumeAfterIdle(host);
    } else {
      std::promise<void> entered;
      auto release = std::async(std::launch::async, [&] {
        entered.set_value();
        p.release();
      });
      const bool started = entered.get_future().wait_for(10s) == std::future_status::ready;
      const bool blocked = release.wait_for(1ms) == std::future_status::timeout;
      gate.proceed.set_value();
      const auto parked = park.get();
      release.get();
      Access::setParkPublishHook(p, nullptr, nullptr);
      check(started && blocked && parked && !gate.timedOut && !slots.live,
            "Release did not serialize with the idle swap");
    }
  }
  check(!slots.live && slots.starts == slots.stops, "An idle overlap leaked a worker");
}

void checkObservedIdleRelease(const Bytes& bytes) {
  for (const bool release : {false, true}) {
    auto host = std::make_unique<Host>(makeObservedProcessor);
    auto& p = static_cast<Processor&>(*host->processor());
    startObservedForResume(*host, bytes);
    check(Access::simulateIdle(p, true), "Missing reserve at close");
    if (release) p.release();
    host.reset();
    check(!slots.live && slots.starts == slots.stops, "Closing with an idle reserve leaked a lease");
  }
}

void checkSharedCapacity(const Bytes& bytes) {
  Host peers(makeProcessor), single(makeProcessor);
  auto& other = static_cast<Processor&>(*peers.processor());
  auto& p = static_cast<Processor&>(*single.processor());
  for (int i = 0; i < 3; ++i) other.loadCatalogAsset(bytes, true, true);
  p.loadCatalogAsset(bytes, true, false);
  other.setGpuRequested(true);
  p.setGpuRequested(true);
  peers.prepare(48000, 64, 2, 2);
  single.prepare(48000, 64, 2, 2);
  const auto starts = slots.starts;
  check(p.setBlockTier(p.catalogReplaceTarget(0).value(), p.restoreGeneration(), true) &&
        slots.starts == starts + 1 && slots.live == 4 && Access::cachedModelMatches(p) &&
        p.latency_samples() == delay, "Single-model handoff failed with three sibling slots");
  // Exercise the compact processor path after the cached model changed.
  pulp::audio::Buffer<float> src(2, 64), dst(2, 64);
  std::array<float, delay> dry{};
  bool heard = false;
  for (int block = 0; block < 64; ++block) {
    for (int i = 0; i < 64; ++i)
      src.channel(0)[i] = src.channel(1)[i] = 0.1f * std::sin(0.031f * (block * 64 + i));
    const auto input = std::as_const(src).view();
    auto output = dst.view();
    single.process(output, input);
    for (int i = 0; i < 64; ++i) {
      dry[(block * 64 + i) % delay] = static_cast<float>(Access::stage(p, 0).input()[i]);
      const float value = dst.channel(0)[i];
      check(std::isfinite(value) && (block * 64 + i >= delay || value == 0), "Invalid compact startup");
      heard |= std::abs(value) > 1e-6f;
    }
  }
  check(heard && !p.gpuStatus().gpuBlocks && !p.gpuStatus().dropoutBlocks,
        "Compact path was silent or reported synthetic GPU delivery");
  // The oldest sample is next. The run need not end on a whole delay.
  for (int i = 0; i < delay; ++i)
    check(Access::stage(p, 0).delayDry(0.0f) == dry[(64 * 64 + i) % delay],
          "Compact playback lost the delayed dry tap");
  auto settings = p.blockSettings(0).value();
  settings.enabled = false;
  check(p.setBlockSettings(0, settings) && slots.live == 3, "Bypass did not free a shared slot");
  other.loadCatalogAsset(bytes, true, true);
  settings.enabled = true;
  {
    Access::Read held(p);
    check(p.setBlockSettings(0, settings) && slots.live == 4 && slots.starts == starts + 2 &&
          p.latency_samples() == delay && !Access::stage(p, 0).a2Prepared() &&
          Access::stage(p, 0).a2Status().reason == "stream_capacity",
          "Re-enable displaced another instance or lost delay when its slot was taken");
  }
  const auto attempts = slots.attempts;
  const auto reserve = p.catalogReplaceTarget(0)->identity;
  settings.input = 0.4f;
  check(p.setBlockSettings(0, settings) && slots.attempts == attempts + 1 && !reserve.expired() &&
        slots.live == 4 && slots.starts == starts + 2, "Failed deferred retry displaced a playing node");
  settings.input = 0.6f;
  check(p.setBlockSettings(0, settings) && slots.attempts == attempts + 1 && !reserve.expired() &&
        p.latency_samples() == delay, "An exhausted capacity retry restarted on a settings edit");
}

// The reference delays the input independently of either transport. Only
// the edited child starts with fresh DSP history, at the next due sample.
struct PlayingChain {
  static constexpr int frames = 64;
  using Audio = std::array<float, frames>;
  struct Reference {
    std::unique_ptr<nam::DSP> dsp;
    std::array<float, delay> ring{};
    std::weak_ptr<const void> identity;
  };
  Host host{makeProcessor};
  Processor& p = static_cast<Processor&>(*host.processor());
  std::vector<Reference> stages;
  int position = 0;
  int mismatch = -1;
  float phase;
  float firstMix = .75f;

  PlayingChain(const Bytes& bytes, size_t count, float offset) : stages(count), phase(offset) {
    for (size_t i = 0; i < count; ++i) {
      p.loadCatalogAsset(bytes, true, true);
      auto settings = p.blockSettings(i).value();
      settings.normalizeModel = false;
      settings.mix = i ? 1.f : .75f; // Exercise both taps, including on a single stage.
      check(p.setBlockSettings(i, settings), "Could not set serial mix");
    }
    p.setGpuRequested(true);
    host.prepare(48000, frames, 2, 2);
    for (size_t i = 0; i < count; ++i) select(bytes, i, false);
  }

  void select(const Bytes& bytes, size_t i, bool high) {
    const auto root = t3k::fixtures::Json::parse(bytes);
    auto& ref = stages[i];
    ref.dsp = nam::get_dsp(root.at("config").at("submodels").at(high ? 1 : 0).at("model"));
    ref.dsp->ResetAndPrewarm(48000, t3k::GpuNam::blockSize);
    ref.identity = p.catalogReplaceTarget(i)->identity;
    check(p.blockTierOptions(i)->high() == high, "Unexpected playing tier");
  }

  uint64_t stamp() const { return 900'000'000ULL + 2'000'000ULL * (position / frames); }

  void play(bool reserve, bool settled, std::size_t reserveIndex = static_cast<std::size_t>(-1)) {
    Audio actual{};
    for (int i = 0; i < frames; ++i)
      actual[i] = .2f + .1f * std::sin(.041f * (position + i) + phase);
    auto expected = actual;
    Access::render(p, actual, stamp());
    for (size_t i = 0; i < stages.size(); ++i) {
      auto& ref = stages[i];
      auto& stage = Access::stage(p, i);
      check(!ref.identity.expired() && ref.identity.lock() == p.catalogReplaceTarget(i)->identity.lock(),
            "A playing sibling was replaced");
      if (reserve && (i == 0 || i == reserveIndex)) {
        check(!stage.a2Prepared() && stage.a2PreparationReason() == "stream_capacity",
              "Expected a delayed capacity reserve");
      } else {
        if (!stage.a2ProviderActive()) {
          auto detail = "Stopped serial stage " + std::to_string(i) + " at frame " +
                        std::to_string(position) + " (" + std::string(stage.a2Status().reason) + ")";
          if (mismatch >= 0) detail += ", first audio mismatch at frame " + std::to_string(mismatch);
          throw std::runtime_error(detail);
        }
        if (settled) check(Access::liveEngine(stage), "Simulated provider never became live");
      }
      std::array<NAM_SAMPLE, frames> due{}, wet{};
      for (int j = 0; j < frames; ++j)
        due[j] = std::exchange(ref.ring[(position + j) % delay], expected[j]);
      if (position >= static_cast<int>(i + 1) * delay) {
        NAM_SAMPLE* in[]{due.data()};
        NAM_SAMPLE* out[]{wet.data()};
        ref.dsp->process(in, out, frames);
      }
      for (int j = 0; j < frames; ++j)
        expected[j] = i ? wet[j] : (1.0f - firstMix) * due[j] + firstMix * wet[j];
    }
    // Keep rendering through the next beginCallback so the diagnostic can
    // distinguish a missing-slice stop from an audio-only discontinuity.
    for (int j = 0; j < frames && mismatch < 0; ++j)
      if (!std::isfinite(actual[j]) || !std::isfinite(expected[j]) || std::abs(actual[j] - expected[j]) > 1e-6f)
        mismatch = position + j;
    if (settled && mismatch >= 0)
      throw std::runtime_error("Serial wet/dry discontinuity at frame " + std::to_string(mismatch));
    check(p.latency_samples() == static_cast<int>(stages.size()) * delay &&
          !Access::protection(p).dropouts.load() && !Access::protection(p).protectedCpuBlocks.load(),
          "Tier change disturbed PDC or tripped protection");
    position += frames;
  }
};

void checkPlaying(const Bytes& bytes, size_t stages, size_t peers, const std::filesystem::path& preset = {}) {
  check(!slots.live, "Leaked slot before playback");
  slots.simulateAll = true;
  PlayingChain chain(bytes, stages, 0.f);
  std::optional<PlayingChain> other;
  if (peers) other.emplace(bytes, peers, 1.7f);
  auto& p = chain.p;
  const auto play = [&](int callbacks, bool reserve = false) {
    for (int i = 0; i < callbacks; ++i) {
      chain.play(reserve, i == callbacks - 1);
      if (other) other->play(false, i == callbacks - 1);
    }
  };
  play(65); // All streams live, 64 frames into a quantum.
  const bool atCapacity = stages + peers == t3k::A2GpuLease::capacity;
  for (bool high : {true, false}) {
    const auto starts = slots.starts, stops = slots.stops, full = slots.full;
    std::optional<Access::Read> held;
    if (atCapacity && !high) held.emplace(p);
    if (preset.empty()) {
      check(p.setBlockTier(p.catalogReplaceTarget(0).value(), p.restoreGeneration(), high),
            "Playing tier edit rejected");
    } else {
      Host author(makeProcessor);
      auto& source = static_cast<Processor&>(*author.processor());
      check(source.deserialize_plugin_state(p.serialize_plugin_state()) &&
            source.setBlockTier(source.catalogReplaceTarget(0).value(), source.restoreGeneration(), high),
            "Could not author tier preset");
      check(!std::filesystem::exists(preset), "Supply a new preset fixture path");
      source.savePreset(preset);
      p.loadPreset(preset);
      std::filesystem::remove(preset);
    }
    chain.select(bytes, 0, high);
    if (held) {
      play(4, true);
      check(slots.starts == starts && slots.stops == stops && slots.live == 4 && !p.serviceA2Control(),
            "Held reader lost ownership during tier edit");
      held.reset();
      check(p.serviceA2Control() && !p.serviceA2Control(), "Expected one deferred promotion");
    }
    check(slots.starts == starts + 1 && slots.stops == stops + 1 &&
          slots.full == full + atCapacity && slots.live == stages + peers,
          "Playing tier edit displaced an independent stream");
    play(144); // Past history warmup, transport lead and all downstream delays.
  }
  if (stages == 2) {
    for (bool undo : {true, false}) {
      check(undo ? p.undoChain() : p.redoChain(), "Playing tier history refused");
      chain.select(bytes, 0, undo);
      play(144);
    }
  }
  if (stages == 4) {
    // A failed promotion must leave the selected reserve playing indefinitely.
    slots.failStart = true;
    check(p.setBlockTier(p.catalogReplaceTarget(0).value(), p.restoreGeneration(), true),
          "Refused promotion lost the tier edit");
    slots.failStart = false;
    chain.select(bytes, 0, true);
    play(48, true);
    check(slots.live == 3 && p.gpuStatus().a2Refusal == "provider_unavailable" && !p.serviceA2Control(),
          "Failed promotion hid the refusal or rearmed the provider");
  }
  // A real missing slice still has to stop this running provider.
  auto& last = Access::stage(p, stages - 1);
  last.beginA2Callback(chain.stamp(), PlayingChain::frames, true);
  last.beginA2Callback(chain.stamp() + 2'000'000ULL, PlayingChain::frames, true);
  check(!last.a2ProviderActive() && last.a2Status().reason == "delivery_stopped" &&
        Access::protectedDelivery(last), "Missing slice did not fail closed");
  slots.simulateAll = false;
}

void checkPresetReserveContinuity(const Bytes& bytes, const std::filesystem::path& preset) {
  check(!slots.live, "Leaked slot before preset reserve case");
  slots.simulateAll = true;
  PlayingChain chain(bytes, 4, 0.0f);
  chain.play(false, false);
  for (int i = 0; i < 64; ++i) chain.play(false, i == 63);
  auto& p = chain.p;
  const auto starts = slots.starts;
  const auto stops = slots.stops;
  {
    Access::Read held(p);
    check(p.setBlockTier(p.catalogReplaceTarget(0).value(), p.restoreGeneration(), true),
          "Could not switch the first playing stage");
    chain.select(bytes, 0, true);
    for (int i = 0; i < 4; ++i) chain.play(true, false);
    check(!Access::stage(p, 0).a2Prepared() && Access::stage(p, 0).a2ReserveOnly() &&
          slots.starts == starts && slots.stops == stops,
          "The first stage did not retain its delayed reserve");

    Host author(makeProcessor);
    auto& source = static_cast<Processor&>(*author.processor());
    check(source.deserialize_plugin_state(p.serialize_plugin_state()),
          "Could not copy the playing preset state");
    check(source.setBlockTier(source.catalogReplaceTarget(1).value(), source.restoreGeneration(), true),
          "Could not author the downstream tier edit");
    check(!std::filesystem::exists(preset), "Supply a new preset path for reserve continuity");
    source.savePreset(preset);
    p.loadPreset(preset);
    std::filesystem::remove(preset);
    chain.select(bytes, 1, true);
    for (int i = 0; i < 4; ++i) chain.play(true, i == 3, 1);
    check(!Access::stage(p, 0).a2Prepared() && Access::stage(p, 0).a2ReserveOnly() &&
          Access::stage(p, 2).a2ProviderActive() && Access::stage(p, 3).a2ProviderActive() &&
          slots.starts == starts && slots.stops == stops,
          "Preset recall rebuilt a reserve or stopped an unchanged downstream stage");
  }
  check(p.serviceA2Control(), "Preset reserve did not retain its deferred retry");
  for (int i = 0; i < 144; ++i) chain.play(false, i == 143);
  check(slots.live == 4 && p.latency_samples() == 4 * delay && !p.gpuStatus().dropoutBlocks,
        "Preset reserve continuity failed after reclamation");
  slots.simulateAll = false;
}

void checkControlHistoryContinuity(const Bytes& bytes) {
  check(!slots.live, "Leaked slot before control history case");
  slots.simulateAll = true;
  PlayingChain chain(bytes, 2, 0.0f);
  for (int i = 0; i < 65; ++i) chain.play(false, i == 64);
  auto& p = chain.p;
  check(p.setBlockTier(p.catalogReplaceTarget(0).value(), p.restoreGeneration(), true),
        "Could not switch the control-history tier");
  chain.select(bytes, 0, true);
  for (int i = 0; i < 144; ++i) chain.play(false, i == 143);
  const auto identity = p.catalogReplaceTarget(0)->identity;
  const auto starts = slots.starts;
  const auto stops = slots.stops;
  auto settings = p.blockSettings(0).value();
  settings.mix = .5f;
  check(p.setBlockSettings(0, settings), "Could not change the mix control");
  chain.firstMix = .5f;
  for (int i = 0; i < 8; ++i) chain.play(false, i == 7);
  check(p.undoChain(), "Mix undo refused");
  chain.firstMix = .75f;
  check(identity.lock() == p.catalogReplaceTarget(0)->identity.lock() && slots.starts == starts &&
            slots.stops == stops && p.latency_samples() == 2 * delay,
        "Mix undo replaced the playing DSP or delay");
  for (int i = 0; i < 144; ++i) chain.play(false, i == 143);
  slots.simulateAll = false;
}

void checkMixPresetContinuity(const Bytes& bytes, const std::filesystem::path& preset) {
  check(!slots.live, "Leaked slot before mix preset case");
  slots.simulateAll = true;
  PlayingChain chain(bytes, 2, 0.0f);
  for (int i = 0; i < 65; ++i) chain.play(false, i == 64);
  auto& p = chain.p;
  const auto firstIdentity = p.catalogReplaceTarget(0)->identity;
  const auto secondIdentity = p.catalogReplaceTarget(1)->identity;
  const auto starts = slots.starts;
  const auto stops = slots.stops;
  const auto latency = p.latency_samples();

  Host author(makeProcessor);
  auto& source = static_cast<Processor&>(*author.processor());
  check(source.deserialize_plugin_state(p.serialize_plugin_state()),
        "Could not copy the playing mix preset state");
  auto settings = source.blockSettings(0).value();
  settings.mix = .5f;
  check(source.setBlockSettings(0, settings), "Could not author the mix-only preset");
  check(!std::filesystem::exists(preset), "Supply a new preset path for mix continuity");
  source.savePreset(preset);
  p.loadPreset(preset);
  std::filesystem::remove(preset);

  chain.firstMix = .5f;
  check(!firstIdentity.expired() && !secondIdentity.expired() &&
            firstIdentity.lock() == p.catalogReplaceTarget(0)->identity.lock() &&
            secondIdentity.lock() == p.catalogReplaceTarget(1)->identity.lock() &&
            slots.starts == starts && slots.stops == stops && p.latency_samples() == latency &&
            !Access::stage(p, 0).a2ReserveOnly() && Access::stage(p, 0).a2ProviderActive() &&
            Access::stage(p, 1).a2ProviderActive(),
        "Mix-only preset recall replaced a playing owner or changed latency");
  for (int i = 0; i < 144; ++i) chain.play(false, i == 143);
  check(slots.live == 2 && p.latency_samples() == latency &&
            !p.gpuStatus().dropoutBlocks && !p.gpuStatus().protectedCpuBlocks,
        "Mix-only preset recall lost exact warmed audio or protection state");
  slots.simulateAll = false;
}

void checkEqHistoryContinuity(const Bytes& bytes) {
  check(!slots.live, "Leaked slot before EQ history case");
  slots.simulateAll = true;
  PlayingChain chain(bytes, 2, 0.0f);
  for (int i = 0; i < 65; ++i) chain.play(false, i == 64);
  auto& p = chain.p;
  const auto baseline = p.serialize_plugin_state();
  const auto firstIdentity = p.catalogReplaceTarget(0)->identity;
  const auto secondIdentity = p.catalogReplaceTarget(1)->identity;
  const auto starts = slots.starts;
  const auto stops = slots.stops;
  const auto latency = p.latency_samples();

  auto settings = p.blockSettings(0).value();
  settings.eq.bands[1].gainDb = 3.0f;
  check(p.setBlockSettings(0, settings), "Could not change the playing block EQ");
  const auto edited = p.serialize_plugin_state();
  check(!firstIdentity.expired() && !secondIdentity.expired() &&
            firstIdentity.lock() == p.catalogReplaceTarget(0)->identity.lock() &&
            secondIdentity.lock() == p.catalogReplaceTarget(1)->identity.lock() &&
            slots.starts == starts && slots.stops == stops && p.latency_samples() == latency,
        "Live EQ edit replaced a playing owner or changed latency");

  check(p.undoChain() && p.serialize_plugin_state() == baseline,
        "EQ undo refused or restored the wrong state");
  check(!firstIdentity.expired() && !secondIdentity.expired() &&
            firstIdentity.lock() == p.catalogReplaceTarget(0)->identity.lock() &&
            secondIdentity.lock() == p.catalogReplaceTarget(1)->identity.lock() &&
            slots.starts == starts && slots.stops == stops && p.latency_samples() == latency,
        "EQ undo cold-restarted the first-stage A2 owner");
  for (int i = 0; i < 144; ++i) chain.play(false, i == 143);

  check(p.redoChain() && p.serialize_plugin_state() == edited,
        "EQ redo refused or restored the wrong state");
  check(!firstIdentity.expired() && !secondIdentity.expired() &&
            firstIdentity.lock() == p.catalogReplaceTarget(0)->identity.lock() &&
            secondIdentity.lock() == p.catalogReplaceTarget(1)->identity.lock() &&
            slots.starts == starts && slots.stops == stops && p.latency_samples() == latency &&
            Access::stage(p, 0).a2ProviderActive() && Access::stage(p, 1).a2ProviderActive(),
        "EQ redo cold-restarted a playing owner or changed latency");
  check(p.undoChain() && p.serialize_plugin_state() == baseline,
        "EQ cleanup undo refused");
  check(!firstIdentity.expired() && !secondIdentity.expired() &&
            firstIdentity.lock() == p.catalogReplaceTarget(0)->identity.lock() &&
            secondIdentity.lock() == p.catalogReplaceTarget(1)->identity.lock() &&
            slots.starts == starts && slots.stops == stops && p.latency_samples() == latency,
        "EQ cleanup undo lost the warmed owner");
  slots.simulateAll = false;
}

void checkConcurrentCallbacks(const Bytes& bytes) {
  check(!slots.live, "Leaked slot before concurrent callback case");
  slots.simulateAll = true;
  PlayingChain first(bytes, 1, 0.0f), second(bytes, 1, 1.7f);
  for (int i = 0; i < 65; ++i) {
    first.play(false, false);
    second.play(false, i == 64);
  }
  std::atomic<bool> failed{false};
  for (int i = 0; i < 8; ++i) {
    std::thread a([&] {
      try { first.play(false, false); } catch (...) { failed.store(true, std::memory_order_relaxed); }
    });
    std::thread b([&] {
      try { second.play(false, false); } catch (...) { failed.store(true, std::memory_order_relaxed); }
    });
    a.join();
    b.join();
    check(!failed.load(std::memory_order_relaxed), "Concurrent callback lost an independent stream");
    check(first.mismatch < 0, "Concurrent callback mismatched the first stream reference");
    check(second.mismatch < 0, "Concurrent callback mismatched the second stream reference");
  }
  check(slots.live == 2 && !Access::protection(first.p).dropouts.load() &&
            !Access::protection(second.p).dropouts.load(),
        "Concurrent callbacks stopped or tripped an independent stream");
  slots.simulateAll = false;
}

void checkProductionProcessClock(const Bytes& bytes) {
  check(!slots.live, "Leaked slot before production clock case");
  slots.simulateAll = true;
  Host host(makeProcessor);
  auto& p = static_cast<Processor&>(*host.processor());
  p.loadCatalogAsset(bytes, true, false);
  p.setGpuRequested(true);
  host.prepare(48000, 64, 2, 2);
  p.setA2CallbackClockForTest(900'000'000ULL, 2'000'000ULL);
  pulp::audio::Buffer<float> input(2, 64), output(2, 64);
  const auto callback = [&](int position) {
    for (int i = 0; i < 64; ++i)
      input.channel(0)[i] = input.channel(1)[i] = .1f * std::sin(.031f * (position + i));
    auto rendered = output.view();
    pulp::format::ProcessContext context{};
    context.num_samples = 64;
    context.process_mode = pulp::format::ProcessMode::Realtime;
    host.process(rendered, std::as_const(input).view(), context);
    for (int i = 0; i < 64; ++i) check(std::isfinite(output.channel(0)[i]), "Production process emitted non-finite audio");
  };
  for (int i = 0; i < 80; ++i) callback(i * 64);
  check(Access::stage(p, 0).a2ProviderActive(), "Production process did not keep live delivery");
  check(p.setBlockTier(p.catalogReplaceTarget(0).value(), p.restoreGeneration(), true),
        "Production process tier edit refused");
  for (int i = 80; i < 240; ++i) callback(i * 64);
  check(Access::stage(p, 0).a2ProviderActive() && Access::liveEngine(Access::stage(p, 0)),
        "Production process lost live delivery across the tier edit");
  p.setA2CallbackClockForTest(900'000'000ULL + 240ULL * 2'000'000ULL - 1'000'000ULL,
                              2'000'000ULL);
  callback(240 * 64);
  check(!Access::stage(p, 0).a2ProviderActive() &&
            Access::stage(p, 0).a2Status().reason == "early_callback" &&
            Access::stage(p, 0).a2Status().earlyCallback.required_ns,
        "Production process accepted an invalid callback interval");
  slots.simulateAll = false;
}

void checkFailures(const Bytes& bytes) {
  {
    Host host(makeProcessor);
    auto& p = four(host, bytes);
    const auto starts = slots.starts;
    // A callback can enter after retirement quiesces but before the
    // replacement provider has finished preparing on the control thread.
    std::optional<Access::Read> reading;
    const t3k::NamStage* playing = nullptr;
    slots.beforeFailedStart = [&] {
      reading.emplace(p);
      playing = &Access::stage(p, 3);
      check(playing->a2PreparationReason() == "stream_capacity", "Missing published reserve");
    };
    slots.failStart = true;
    tier(p, true);
    slots.failStart = false;
    slots.beforeFailedStart = {};
    check(reading && playing && playing->a2PreparationReason() == "stream_capacity" &&
          playing->a2Status().reason == "stream_capacity" && !playing->a2Prepared(),
          "Failed retry mutated a reserve already visible to a reader");
    check(Access::Read(p).rig != reading->rig && &Access::stage(p, 3) == playing,
          "Retry status must be published without replacing the playing delay");
    reading.reset();
    check(slots.starts == starts + 1 && slots.live == 3 &&
          p.gpuStatus().a2Refusal == "provider_unavailable",
          "Failed retry leaked, repeated a start or hid the final refusal");
    checkReserve(p, bytes, 1);
    auto settings = p.blockSettings(3).value();
    settings.input = 0.4f;
    check(p.setBlockSettings(3, settings) && p.gpuStatus().a2Refusal == "provider_unavailable" &&
          slots.starts == starts + 1, "A settings edit forgot the refusal or retried a failed provider");
    enable(p, false);
    enable(p, true);
    check(p.gpuStatus().a2Refusal.empty() && Access::stage(p, 3).a2Prepared() &&
          slots.live == 4, "A fresh provider inherited a previous retry failure");
  }
  {
    Host host(makeProcessor);
    auto& p = four(host, bytes);
    const auto starts = slots.starts;
    slots.noRecord = true;
    tier(p, true);
    slots.noRecord = false;
    check(slots.starts == starts && slots.live == 3 &&
          Access::stage(p, 3).a2PreparationReason() == "no_record", "Calibration failure retried");
    checkReserve(p, bytes, 1);
  }
  {
    Host host(makeProcessor);
    auto& p = four(host, bytes);
    auto root = t3k::fixtures::Json::parse(bytes.begin(), bytes.end());
    auto& children = root["config"]["submodels"];
    std::swap(children[0]["model"], children[1]["model"]);
    const auto text = root.dump();
    const Bytes reversed(text.begin(), text.end());
    Access::protection(p).dropouts.store(1);
    const auto attempts = slots.attempts;
    // Lite is now the second child, Full the first.
    p.loadCatalogAsset(reversed, true, false, p.catalogReplaceTarget(3));
    checkReserve(p, reversed, 1);
    tier(p, true);
    checkReserve(p, reversed, 0, delay + 1024);
    check(p.undoChain() && p.redoChain(), "Protected history failed");
    check(p.deserialize_plugin_state(p.serialize_plugin_state()), "Protected restore failed");
    check(p.gpuStatus().dropoutBlocks == 1 && slots.attempts == attempts && !slots.live &&
          !p.gpuStatus().gpuActive(), "Protected edit rearmed admission or reset the guard");
    checkReserve(p, reversed, 0);
    enable(p, false);
    enable(p, true);
    checkReserve(p, reversed, 0);
    p.loadCatalogAsset(bytes, true, true);
    check(slots.attempts == attempts && p.gpuStatus().dropoutBlocks == 1 &&
          p.latency_samples() == 4 * delay && !Access::stage(p, 4).latencySamples(),
          "Guarded append added a fifth delay or restarted admission");
  }
}
} // namespace

int main(int argc, char** argv) {
  try {
    check(argc == 2 || argc == 3,
          "Supply a new preset path and optionally capture, capture-io, pdc, held, history, loss, toggle, tier, preset, preset-reserve, control-history, mix-preset, eq-history, concurrent, process-clock, observed, idle-resume, stale-tier, fifth, history-reserve, history-cpu, fifth-undo, fifth-preset, fifth-guard, refused-preset or ineligible");
    const std::string_view which = argc == 3 ? argv[2] : "";
    check(which.empty() || which == "capture" || which == "capture-io" || which == "capture-io-queued" || which == "capture-io-foreign" || which == "capture-io-owner-race" || which == "capture-io-empty-publish" || which == "capture-io-pause-reuse" || which == "capture-io-deadline" || which == "capture-io-deadline-crossing" || which == "capture-io-deadline-grace" || which == "capture-io-barrier-expiry" || which == "capture-io-pause-expiry" || which == "capture-io-writing-grace" || which == "pdc" || which == "held" || which == "history" || which == "loss" || which == "toggle" ||
          which == "tier" || which == "preset" || which == "preset-reserve" ||
          which == "control-history" || which == "mix-preset" || which == "eq-history" ||
          which == "concurrent" || which == "process-clock" ||
          which == "observed" || which == "idle-resume" || which == "stale-tier" || which == "fifth" ||
          which == "history-reserve" || which == "history-cpu" ||
          which == "fifth-undo" || which == "fifth-preset" || which == "fifth-guard" ||
          which == "refused-preset" || which == "ineligible",
          "Unknown handoff case");
    const auto bytes = t3k::fixtures::a2SignalBytes();
    const auto history = t3k::fixtures::a2HistoryBytes();
    if (which.empty() || which == "capture") {
      checkA2Capture(bytes);
      checkA2CaptureActivation(bytes);
      checkA2CaptureOversize(bytes);
    }
    if (which == "capture-io") {
      const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
      checkAutomaticCaptureExport(bytes, std::filesystem::absolute(
          std::filesystem::path(argv[1]).parent_path() / ("capture-io-" + std::to_string(nonce))));
    }
    if (which == "capture-io-queued") {
      const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
      checkQueuedReprepare(bytes, std::filesystem::absolute(
          std::filesystem::path(argv[1]).parent_path() / ("capture-io-queued-" + std::to_string(nonce))));
    }
    if (which == "capture-io-foreign") {
      const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
      checkCaptureModeIsolation(bytes, std::filesystem::absolute(
          std::filesystem::path(argv[1]).parent_path() / ("capture-io-foreign-" + std::to_string(nonce))));
    }
    if (which == "capture-io-owner-race") {
      const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
      checkOwnerPublicationRace(bytes, std::filesystem::absolute(
          std::filesystem::path(argv[1]).parent_path() / ("capture-io-owner-race-" + std::to_string(nonce))));
    }
    if (which == "capture-io-empty-publish") {
      const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
      checkPublishedCancellationRetires(bytes, std::filesystem::absolute(
          std::filesystem::path(argv[1]).parent_path() / ("capture-io-empty-publish-" + std::to_string(nonce))));
    }
    if (which == "capture-io-pause-reuse") {
      auto processor = Access::fixedProcessor();
      Access::setPauseDecisionForTest(*processor, 4, true);
      Access::setPauseDecisionForTest(*processor, 4, false);
      Access::setPauseDecisionForTest(*processor, 4, true); // Must abort on stale reached state.
    }
    if (which == "capture-io-deadline") {
      const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
      checkDeadlineDisposition(bytes, std::filesystem::absolute(
          std::filesystem::path(argv[1]).parent_path() / ("capture-io-deadline-" + std::to_string(nonce))));
    }
    if (which == "capture-io-deadline-crossing") {
      const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
      checkDeadlineCrossingLock(bytes, std::filesystem::absolute(
          std::filesystem::path(argv[1]).parent_path() / ("capture-io-deadline-crossing-" + std::to_string(nonce))));
    }
    if (which == "capture-io-deadline-grace") {
      const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
      checkDeadlineCrossingLock(bytes, std::filesystem::absolute(
          std::filesystem::path(argv[1]).parent_path() / ("capture-io-deadline-grace-" + std::to_string(nonce))), true);
    }
    if (which == "capture-io-barrier-expiry") {
      const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
      checkDeadlineBarrierExpiry(bytes, std::filesystem::absolute(
          std::filesystem::path(argv[1]).parent_path() / ("capture-io-barrier-expiry-" + std::to_string(nonce))));
    }
    if (which == "capture-io-pause-expiry") {
      checkWriterThreadExceptionRelay();
      checkPauseDecisionCAS();
      const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
      checkCapturePauseClassExpiry(bytes, std::filesystem::absolute(
          std::filesystem::path(argv[1]).parent_path() / ("capture-io-pause-expiry-" + std::to_string(nonce))));
      checkExpiredPostArmLifecycle(bytes, std::filesystem::absolute(
          std::filesystem::path(argv[1]).parent_path() / ("capture-io-post-arm-expiry-" + std::to_string(nonce))));
    }
    if (which == "capture-io-writing-grace") {
      const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
      checkWritingGrace(bytes, std::filesystem::absolute(
          std::filesystem::path(argv[1]).parent_path() / ("capture-io-writing-grace-" + std::to_string(nonce))));
    }
    if (which.empty() || which == "pdc") checkParallelPdc(bytes);
    if (which.empty() || which == "tier") {
      checkPlaying(bytes, 4, 0);
      checkPlaying(bytes, 2, 0);
      checkPlaying(bytes, 1, 3);
    }
    if (which.empty() || which == "preset") checkPlaying(bytes, 2, 2, argv[1]);
    if (which.empty() || which == "preset-reserve") checkPresetReserveContinuity(bytes, argv[1]);
    if (which.empty() || which == "control-history") checkControlHistoryContinuity(bytes);
    if (which.empty() || which == "mix-preset") checkMixPresetContinuity(bytes, argv[1]);
    if (which.empty() || which == "eq-history") checkEqHistoryContinuity(bytes);
    if (which.empty() || which == "concurrent") checkConcurrentCallbacks(bytes);
    if (which.empty() || which == "process-clock") checkProductionProcessClock(bytes);
    if (which.empty() || which == "observed") {
      checkObservedStopMode(bytes);
      checkTransportContinuity(bytes);
      checkTransportContinuity(history);
      checkTransportContinuity(history, true);
      checkObservedHost(bytes);
      checkObservedPreset(bytes, argv[1]);
      checkObservedRelease(bytes);
      checkObservedRetry(bytes, false);
      checkObservedRetry(bytes, true);
      checkObservedOptInRace(bytes);
      Access::checkObservedPublication();
      Access::checkMeterPeaks();
      checkObservedIdle(bytes);
    }
    if (which.empty() || which == "idle-resume") {
      checkObservedIdleResume(bytes);
      checkObservedIdleFour(bytes);
      checkObservedIdleStopModes(bytes);
      for (const auto third : {ThirdStop::park, ThirdStop::toggle, ThirdStop::tier})
        checkObservedIdleLateLimit(bytes, third);
      for (const auto how : {LateEdit::once, LateEdit::twice, LateEdit::faulted, LateEdit::inFlight})
        checkLateLimitAfterEdit(bytes, how);
      checkEditsBelowLateLimit(bytes);
      checkEditsAtLateLimit(bytes, argv[1]);
      checkLateLimitDuringEdit(bytes, argv[1]);
      checkSwitchAtLateLimit(bytes);
      checkUndoAtLateLimit(bytes);
      checkFifthPlaysOnAtLateLimit(history);
      checkObservedIdleProtection(bytes);
      checkObservedIdleOverlap(bytes);
      checkParkInterleaving(history);
      checkLiveReturn(history);
      checkObservedIdleRelease(bytes);
      Access::checkObservedPublication();
    }
    if (which.empty() || which == "stale-tier") checkObservedStaleTier(bytes);
    if (which.empty() || which == "fifth") {
      checkObservedFifth(bytes);
      checkUnavailableVacancy(bytes, false);
      checkUnavailableVacancy(bytes, true);
      checkObservedFailedFifth(bytes);
    }
    if (which.empty() || which == "history-reserve") checkObservedHistoryReservationAccounting(bytes, argv[1]);
    if (which.empty() || which == "history-cpu") {
      checkRetainedCpuHistory(bytes);
      checkSmallerCpuHistory(bytes);
    }
    if (which.empty() || which == "fifth-undo") checkObservedUndoFifth(bytes);
    if (which.empty() || which == "fifth-preset") checkObservedReenableFifth(bytes, argv[1], false);
    if (which.empty() || which == "fifth-guard") checkObservedReenableFifth(bytes, argv[1], true);
    if (which.empty() || which == "refused-preset") checkObservedRefusedPreset(bytes, argv[1]);
    if (which.empty() || which == "ineligible") checkObservedIneligible(bytes);
    if (which.empty() || which == "ineligible") checkObservedRefusalRow(bytes);
    if (which.empty() || which == "ineligible") checkObservedRefusedThenChanges(bytes);
    if (which.empty()) t3k::NamStageTestAccess::checkMoveOrder(bytes);
    if (which.empty() || which == "loss") {
      for (const auto stop : {Stop::provider, Stop::early, Stop::offline, Stop::sibling})
        checkExactStop(history, stop, Then::nothing);
      for (const auto then : {Then::early, Then::offline, Then::sibling, Then::reserveFails, Then::reserveHalfDone,
                              Then::reserveStaysNan, Then::tier,
                              Then::prepare})
        checkExactStop(history, Stop::provider, then);
      checkProviderLoss(bytes, true);
      checkProviderLoss(bytes, false);
      checkMisses(history, First::miss, "IO");
      checkMisses(history, First::miss, "IHHO");
      checkMisses(history, First::miss, "IOFFFFFFFFIHO");
      checkMisses(history, First::miss, "IOIO");
      checkMisses(history, First::provider, "IO");
      checkMisses(history, First::provider, "FFFFFFFIO");
      checkMisses(history, First::sibling, "FFFFFFFFFFFFFFFFFFFFIO");
      checkMisses(history, First::miss, "IO", true);
      checkMisses(history, First::miss, "IHR");
      checkMisses(history, First::stale, "IR");
      constexpr unsigned lead = t3k::a2::providerConfig.lead;
      for (unsigned at = 1; at <= lead; ++at) {
        checkMissDuringStartup(bytes, at, false);
        if (at < lead) checkMissDuringStartup(bytes, at, true);
      }
      for (const auto loss : {Loss::stop, Loss::miss, Loss::missThenStop}) {
        checkDelayedResync(history, 20, 2, loss);
        checkDelayedResync(history, 20, 1, loss);
      }
      checkLostShadowInputInHandoff(history, 0);
      checkLostShadowInputInHandoff(history, 1);
      // The shadow is exact again after its history and one whole delay line.
      constexpr int recovered = Access::historyBlocks + static_cast<int>(lead) + 2;
      checkLostShadowInput(bytes, recovered, false);
      checkLostShadowInput(bytes, recovered - 1, true);
      checkLostShadowInput(bytes, 0, true);
      checkLostShadowInput(bytes, -20, true);
      checkLostShadowInput(bytes, -recovered - 5, false);
    }
    if (which.empty() || which == "held") {
      checkHeldReader(bytes, false);
      checkHeldReader(bytes, true);
    }
    if (which.empty() || which == "toggle") {
      checkGpuToggleReclaimsRetired(bytes);
      checkGpuToggleAcrossTimeout(bytes);
      checkGpuToggleCancelled(bytes, false);
      checkGpuToggleCancelled(bytes, true);
    }
    if (which.empty() || which == "history") {
      checkPresetHistory(bytes, argv[1]);
      checkRevokedDeliveryRestore(bytes, argv[1]);
      checkEarlyHistory(bytes);
    }
    if (which.empty()) {
      checkEdits(bytes, argv[1]);
      checkSharedCapacity(bytes);
      checkFailures(bytes);
    }
    check(!slots.live && slots.stops == slots.starts, "Unbalanced teardown");
    std::cout << "A2 handoff passed with simulated admission and delayed CPU audio only.\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
