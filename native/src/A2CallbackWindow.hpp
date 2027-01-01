#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>

#if defined(__APPLE__)
#include <mach/mach_time.h>
#endif

namespace t3k::a2 {

// A shared entry stamp with this value means "record nothing": the window's own start reads as 0, which is
// below any armed earliest start (arm() refuses 0), so an armed window takes no further callback.
inline constexpr std::uint64_t stopEntryStamp = 1;

// mach_absolute_time in ticks, or 0 where there is none. Convert ticks with the timebase
// (read off the audio thread) using wide integers: ns = ticks * numer / denom.
inline std::uint64_t machTicks() noexcept {
#if defined(__APPLE__)
  return mach_absolute_time();
#else
  return 0;
#endif
}

// One explicitly requested interval for one processor. No audio samples,
// model data or account information. Retain original clock readings even
// for a failed window. The host schedule is a separate input to verification.
class CallbackWindow {
public:
  struct Delivery {
    std::uint64_t gpuBlocks = 0;
    std::uint64_t fallbackBlocks = 0;
    std::uint64_t dropouts = 0;
    std::uint64_t protectedCpuBlocks = 0;
    bool live = false;
    bool protectedAudio = false;
  };

  struct Block {
    // startNs and endNs are this processor's own steady_clock readings at entry and exit
    // of its process(). cycleNs is nonzero only for a processor driven from a shared outer
    // callback: the outer callback's entry stamp, the same for every lane in that cycle. It
    // gates the window and identifies the cycle. It is never a lane's start.
    std::uint64_t startNs = 0;
    std::uint64_t endNs = 0;
    std::uint64_t cycleNs = 0;
    std::uint64_t startTicks = 0;  // mach_absolute_time at entry and exit; 0 where unavailable.
    std::uint64_t endTicks = 0;
    std::int64_t hostTimeNs = 0;
    bool hostTimeValid = false;
    std::int64_t position = 0;
    bool positionValid = false;
    std::int64_t steadySample = 0;
    bool steadySampleValid = false;
    bool timingDiscontinuity = false;
    std::uint64_t rigGeneration = 0;
    double sampleRate = 0;
    std::uint32_t frames = 0;
    bool realtime = false;
    bool discontinuity = false;
    Delivery before, after;
  };

  // At 44.1 kHz, 147 callbacks at any of 32/64/128 frames contain a
  // whole number of 128-frame model quanta. At 48/96 kHz use powers of two.
  static constexpr std::size_t capacity = 4 * 147;
  struct Window {
    std::uint64_t earliestNs = 0;
    std::size_t count = 0;
    std::size_t target = 0;
    std::uint32_t rate = 0;
    std::uint32_t frames = 0;
    bool failed = false; // Frozen in the same transition that detaches the window.
    std::array<Block, capacity> blocks{};
  };

private:
  // The entire lifecycle, ticket and failure verdict travel in one lock-free
  // word. A callback with an old ticket cannot enter a rearmed window. Once
  // Complete or Taken is published, no callback can change its verdict.
  using Word = std::uint64_t;
  enum class Phase : Word { Idle, Control, ArmedEmpty, ArmedPartial, Writing, Complete, Taken };
  static constexpr Word phaseMask = 7;
  static constexpr Word failureBit = 8;
  static constexpr unsigned ticketShift = 4;
  static constexpr Word encode(Word ticket, Phase phase, bool failed = false) noexcept {
    return (ticket << ticketShift) | static_cast<Word>(phase) | (failed ? failureBit : 0);
  }
  static constexpr Phase phase(Word word) noexcept { return static_cast<Phase>(word & phaseMask); }
  static constexpr bool failed(Word word) noexcept { return (word & failureBit) != 0; }
  static constexpr Word ticket(Word word) noexcept { return word >> ticketShift; }
  static_assert(std::atomic<Word>::is_always_lock_free);
  std::atomic<Word> state_{encode(0, Phase::Idle)};
  Word ticket_ = 0; // Control thread only; never reused.
  std::unique_ptr<Window> window_;

  void finishWriting(bool wrote) noexcept {
    if (wrote) ++window_->count;
    auto current = state_.load(std::memory_order_relaxed);
    for (;;) {
      const auto nextPhase = window_->count == window_->target ? Phase::Complete :
          window_->count == 0 ? Phase::ArmedEmpty : Phase::ArmedPartial;
      const auto next = encode(ticket(current), nextPhase, failed(current));
      if (state_.compare_exchange_weak(current, next, std::memory_order_release,
                                       std::memory_order_relaxed)) return;
    }
  }

public:
  // Control thread. Allocate and touch all storage before publishing it.
  template<class BeforePublish>
  bool arm(std::uint64_t earliestNs, std::uint32_t rate, std::uint32_t frames,
           BeforePublish beforePublish) {
    static_assert(std::is_nothrow_invocable_r_v<bool, BeforePublish&>);
    if (!earliestNs || (rate != 44100 && rate != 48000 && rate != 96000) ||
        (frames != 32 && frames != 64 && frames != 128)) return false;
    auto next = std::make_unique<Window>();
    next->earliestNs = earliestNs;
    next->rate = rate;
    next->frames = frames;
    next->target = rate == 44100 ? capacity : 512;
    Word expected = encode(0, Phase::Idle);
    if (!state_.compare_exchange_strong(expected, encode(0, Phase::Control),
                                        std::memory_order_acquire)) return false;
    if (ticket_ == (UINT64_MAX >> ticketShift)) {
      state_.store(encode(0, Phase::Idle), std::memory_order_release);
      return false;
    }
    ++ticket_;
    window_ = std::move(next);
    if (!beforePublish()) {
      window_.reset();
      state_.store(encode(0, Phase::Idle), std::memory_order_release);
      return false;
    }
    state_.store(encode(ticket_, Phase::ArmedEmpty), std::memory_order_release);
    return true;
  }
  bool arm(std::uint64_t earliestNs, std::uint32_t rate, std::uint32_t frames) {
    return arm(earliestNs, rate, frames, []() noexcept { return true; });
  }

  // Control thread only. A partial window remains identifiable by count.
  // Never wait for a callback or free its storage from the audio thread.
  std::unique_ptr<Window> take(bool includePartial = false) noexcept {
    auto expected = state_.load(std::memory_order_relaxed);
    const auto observedTicket = ticket(expected);
    for (;;) {
      const auto currentPhase = phase(expected);
      if (ticket(expected) != observedTicket ||
          (currentPhase != Phase::Complete &&
           !(includePartial && (currentPhase == Phase::ArmedEmpty || currentPhase == Phase::ArmedPartial))))
        return {};
      if (state_.compare_exchange_weak(expected, encode(observedTicket, Phase::Taken, failed(expected)),
                                       std::memory_order_acquire, std::memory_order_relaxed)) break;
    }
    window_->failed = failed(expected);
    auto result = std::move(window_);
    state_.store(encode(0, Phase::Idle), std::memory_order_release);
    return result;
  }

  // Post-publication rollback may discard only a demonstrably empty window.
  // A writer or completed callback keeps its rows for diagnostic export.
  bool rollbackEmpty() noexcept {
    auto expected = state_.load(std::memory_order_acquire);
    const auto observedTicket = ticket(expected);
    while (phase(expected) == Phase::ArmedEmpty && ticket(expected) == observedTicket) {
      if (state_.compare_exchange_weak(expected, encode(0, Phase::Idle),
                                       std::memory_order_acq_rel, std::memory_order_acquire)) {
        window_.reset();
        return true;
      }
    }
    return false;
  }

  void markFailed() noexcept {
    auto current = state_.load(std::memory_order_acquire);
    const auto observedTicket = ticket(current);
    for (;;) {
      const auto currentPhase = phase(current);
      if (ticket(current) != observedTicket ||
          (currentPhase != Phase::ArmedEmpty && currentPhase != Phase::ArmedPartial &&
           currentPhase != Phase::Writing)) return;
      if (failed(current)) return;
#if defined(T3K_TEST_WINDOW_MARK_HOOK)
      T3K_TEST_WINDOW_MARK_HOOK();
#endif
      if (state_.compare_exchange_weak(current, current | failureBit,
                                       std::memory_order_acq_rel, std::memory_order_acquire)) return;
    }
  }

  bool idle() const noexcept { return phase(state_.load(std::memory_order_relaxed)) == Phase::Idle; }
  bool finished() const noexcept { return phase(state_.load(std::memory_order_acquire)) == Phase::Complete; }
#if defined(T3K_TEST_A2_HANDOFF) && T3K_TEST_A2_HANDOFF
  bool writingForTest() const noexcept {
    return phase(state_.load(std::memory_order_acquire)) == Phase::Writing;
  }
#endif
  bool completedFailed() const noexcept {
    const auto current = state_.load(std::memory_order_acquire);
    return phase(current) == Phase::Complete && failed(current);
  }
  std::uint64_t activeTicket() const noexcept {
    const auto current = state_.load(std::memory_order_acquire);
    return phase(current) == Phase::Idle || phase(current) == Phase::Control ? 0 : ticket(current);
  }
  // Control thread only, while arm() calls BeforePublish and before the
  // Armed ticket becomes visible to the audio callback.
  std::uint64_t publishingTicketForControl() const noexcept { return ticket_; }

  // One audio writer. The token remains on the callback stack. An early
  // return keeps an invalid entry instead of silently skipping a callback.
  class Writer {
    friend class CallbackWindow;
    CallbackWindow* owner_ = nullptr;
    explicit Writer(CallbackWindow* owner) noexcept : owner_(owner) {}
  public:
    Writer(const Writer&) = delete;
    Writer& operator=(const Writer&) = delete;
    Writer(Writer&& other) noexcept : owner_(std::exchange(other.owner_, nullptr)) {}
    Writer& operator=(Writer&&) = delete;
    ~Writer() {
      if (owner_) owner_->finishWriting(true);
    }
    explicit operator bool() const noexcept { return owner_ != nullptr; }
    Block& block() const noexcept {
      auto& window = *owner_->window_;
      return window.blocks[window.count];
    }
  };

  template<class Clock>
  Writer begin(Clock now) noexcept {
    static_assert(std::is_nothrow_invocable_r_v<std::uint64_t, Clock&>);
    auto expected = state_.load(std::memory_order_relaxed);
    if (phase(expected) != Phase::ArmedEmpty && phase(expected) != Phase::ArmedPartial)
      return Writer(nullptr);
    const auto observedTicket = ticket(expected);
    const std::uint64_t startNs = now();
    // A zero reading (the stop stamp) is refused before the window is touched. arm() never accepts zero, so it
    // could never start a block, and taking the writing state first would let a control-thread take() see nothing.
    if (!startNs) return Writer(nullptr);
    for (;;) {
      if (ticket(expected) != observedTicket ||
          (phase(expected) != Phase::ArmedEmpty && phase(expected) != Phase::ArmedPartial))
        return Writer(nullptr);
      if (state_.compare_exchange_weak(expected, encode(ticket(expected), Phase::Writing, failed(expected)),
                                       std::memory_order_acquire, std::memory_order_relaxed)) break;
    }
#if defined(T3K_TEST_WINDOW_HOOK)
    T3K_TEST_WINDOW_HOOK();  // Tests only: a synchronous observation point while the writer holds the window.
#endif
    if (startNs < window_->earliestNs) {
      finishWriting(false);
      return Writer(nullptr);
    }
    window_->blocks[window_->count].startNs = startNs;
    return Writer(this);
  }
};

} // namespace t3k::a2
