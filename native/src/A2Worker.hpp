#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <exception>
#include <thread>
#include <utility>

#if defined(__APPLE__)
#include <dispatch/dispatch.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#include <pthread.h>
#endif

namespace t3k {

// Which thread hands blocks to the GPU. The SDK's own worker runs at the
// user-interactive class and can wake several milliseconds late.
enum class A2WorkerMode : std::uint8_t {
  none,        // no transport, or a test that drives it
  realtime,    // this file's thread, with a time constraint policy
  sdk_fallback // the system refused the policy or the thread
};

constexpr const char* a2WorkerModeName(A2WorkerMode mode) noexcept {
  switch (mode) {
    case A2WorkerMode::realtime: return "realtime";
    case A2WorkerMode::sdk_fallback: return "sdk_fallback";
    case A2WorkerMode::none: break;
  }
  return "none";
}

// One thread per prepared GPU node. A shared thread would let one instance's
// slow hand-over delay the others, and would need its own lifetime across
// instances. A2GpuLease admits four A2 streams. A1 streams have no such limit.
//
// start() and stop() belong to the control thread, post() to the audio writer.
// The step runs only between begin() and the return of stop(), so its context
// must outlive stop() and must not be prepared or released in between.
class A2Worker {
public:
  using Step = void (*)(void*) noexcept;
  using Policy = bool (*)(std::uint64_t blockNs) noexcept;

  A2Worker() = default;
  A2Worker(const A2Worker&) = delete;
  A2Worker& operator=(const A2Worker&) = delete;
  ~A2Worker() { stop(); }

  // Calling thread only. An eighth of a block to collect and submit, finished
  // within a quarter. Every four instances ask for at most half of one core.
  // macOS raises a computation below half the constraint, so keep that ratio.
  //
  // The SDK wants an external pump on the audio workgroup or at the
  // user-interactive class, because a calibration covers no slower thread. A
  // time constraint replaces the class. It runs in the real-time band, like
  // the threads of an audio workgroup and above the user-interactive class.
  static bool setTimeConstraint(std::uint64_t blockNs) noexcept {
#if defined(__APPLE__)
    mach_timebase_info_data_t base{};
    if (!blockNs || blockNs > 1'000'000'000ULL || mach_timebase_info(&base) != KERN_SUCCESS || !base.numer)
      return false;
    const auto ticks = [&](std::uint64_t ns) {
      return static_cast<std::uint32_t>(ns * base.denom / base.numer);
    };
    thread_time_constraint_policy_data_t wanted{};
    wanted.period = ticks(blockNs);
    wanted.computation = ticks(blockNs / 8);
    wanted.constraint = ticks(blockNs / 4);
    wanted.preemptible = TRUE;
    const auto self = pthread_mach_thread_np(pthread_self());
    if (thread_policy_set(self, THREAD_TIME_CONSTRAINT_POLICY, reinterpret_cast<thread_policy_t>(&wanted),
                          THREAD_TIME_CONSTRAINT_POLICY_COUNT) != KERN_SUCCESS)
      return false;
    // Ask the system what the thread really has. It may allow more computation.
    thread_time_constraint_policy_data_t actual{};
    mach_msg_type_number_t count = THREAD_TIME_CONSTRAINT_POLICY_COUNT;
    boolean_t isDefault = FALSE;
    constexpr int userInteractivePriority = 47;
    thread_extended_info_data_t scheduled{};
    mach_msg_type_number_t size = THREAD_EXTENDED_INFO_COUNT;
    if (thread_info(self, THREAD_EXTENDED_INFO, reinterpret_cast<thread_info_t>(&scheduled), &size) !=
            KERN_SUCCESS || scheduled.pth_priority <= userInteractivePriority)
      return false;
    return thread_policy_get(self, THREAD_TIME_CONSTRAINT_POLICY, reinterpret_cast<thread_policy_t>(&actual),
                             &count, &isDefault) == KERN_SUCCESS &&
           !isDefault && actual.period == wanted.period && actual.computation >= wanted.computation &&
           actual.constraint == wanted.constraint;
#else
    (void)blockNs;
    return false;
#endif
  }

  // Creates the thread and waits until it holds the policy. False leaves no
  // thread behind, and the caller uses the SDK's worker instead.
  bool start(std::uint64_t blockNs, Policy policy = setTimeConstraint,
             const char* name = "tone3000.a2.worker") noexcept {
#if defined(__APPLE__)
    if (thread_.joinable() || !blockNs || !policy) return false;
    wake_ = dispatch_semaphore_create(0);
    admission_ = dispatch_semaphore_create(0);
    begin_ = dispatch_semaphore_create(0);
    if (!wake_ || !admission_ || !begin_) {
      freeSemaphores();
      return false;
    }
    step_ = nullptr;
    context_ = nullptr;
    running_.store(true, std::memory_order_relaxed);
    admitted_ = false;
    try {
      thread_ = std::thread([this, blockNs, policy, name] { run(blockNs, policy, name); });
    } catch (const std::exception&) {
      running_.store(false, std::memory_order_relaxed);
      freeSemaphores();
      return false;
    }
    dispatch_semaphore_wait(admission_, DISPATCH_TIME_FOREVER);
    if (admitted_) return true;
    thread_.join();
    running_.store(false, std::memory_order_relaxed);
    freeSemaphores(); // so that post() does nothing beside the SDK's worker
    return false;
#else
    (void)blockNs;
    (void)policy;
    (void)name;
    return false;
#endif
  }

  // Once per successful start(), after the context is ready for its first step.
  void begin(void* context, Step step) noexcept {
    if (!thread_.joinable()) return;
    context_ = context;
    step_ = step;
#if defined(__APPLE__)
    dispatch_semaphore_signal(begin_);
#endif
  }

  // Audio thread. Never blocks or allocates. False without a thread to wake.
  bool post() noexcept {
#if defined(__APPLE__)
    if (!wake_) return false;
    dispatch_semaphore_signal(wake_);
    return true;
#else
    return false;
#endif
  }

  // Runs one last step so that no accepted input stays behind, then joins.
  void stop() noexcept {
    if (thread_.joinable()) {
      running_.store(false, std::memory_order_release);
#if defined(__APPLE__)
      if (!step_) dispatch_semaphore_signal(begin_);
      dispatch_semaphore_signal(wake_);
#endif
      thread_.join();
    }
    step_ = nullptr;
    context_ = nullptr;
#if defined(__APPLE__)
    freeSemaphores();
#endif
  }

  bool active() const noexcept { return thread_.joinable(); }

private:
#if defined(__APPLE__)
  // No provider in the SDK signals completion, so look every quarter block
  // while a block can be in flight. Eight blocks without a post means that
  // the host stopped or the stream left the GPU. Then wait for the next post.
  static constexpr unsigned pollsPerBlock = 4, busyPolls = 8 * pollsPerBlock;
  static constexpr std::int64_t idleNs = 250'000'000;
  static constexpr int maximumCoalescedPosts = 1024;

  void freeSemaphores() noexcept {
    for (auto* semaphore : {&wake_, &admission_, &begin_})
      if (*semaphore) dispatch_release(std::exchange(*semaphore, nullptr));
  }

  void run(std::uint64_t blockNs, Policy policy, const char* name) noexcept {
    pthread_setname_np(name);
    admitted_ = policy(blockNs);
    const bool admitted = admitted_;
    dispatch_semaphore_signal(admission_);
    if (!admitted) return;
    dispatch_semaphore_wait(begin_, DISPATCH_TIME_FOREVER); // begin() or stop()
    if (!step_) return;
    const auto poll = static_cast<std::int64_t>(blockNs / pollsPerBlock);
    unsigned quiet = 0;
    while (running_.load(std::memory_order_acquire)) {
      step_(context_);
      const auto wait = quiet < busyPolls ? poll : idleNs;
      if (dispatch_semaphore_wait(wake_, dispatch_time(DISPATCH_TIME_NOW, wait))) {
        if (quiet < busyPolls) ++quiet;
        continue;
      }
      quiet = 0;
      // One step covers every post made so far. A later one stays pending.
      for (int i = 0; i < maximumCoalescedPosts && !dispatch_semaphore_wait(wake_, DISPATCH_TIME_NOW); ++i) {}
    }
    step_(context_);
  }

  dispatch_semaphore_t wake_ = nullptr, admission_ = nullptr, begin_ = nullptr;
#endif
  std::thread thread_;
  std::atomic<bool> running_{false};
  bool admitted_ = false; // published through admission_
  Step step_ = nullptr;   // published through begin_
  void* context_ = nullptr;
};

} // namespace t3k
