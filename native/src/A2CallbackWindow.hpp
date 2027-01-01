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
    std::array<Block, capacity> blocks{};
  };

private:
  // The armed state is a fresh ticket. If control cancels and re-arms
  // while the writer reads its clock, that writer cannot enter the new window.
  using Ticket = std::uint64_t;
  enum State : Ticket { empty, control, writing, complete, firstTicket };
  static_assert(std::atomic<Ticket>::is_always_lock_free);
  std::atomic<Ticket> state_{empty};
  Ticket ticket_ = firstTicket - 1; // Only accessed under control or writing.
  std::unique_ptr<Window> window_;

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
    Ticket expected = empty;
    if (!state_.compare_exchange_strong(expected, control, std::memory_order_acquire)) return false;
    if (ticket_ == UINT64_MAX) {
      state_.store(empty, std::memory_order_release);
      return false;
    }
    ++ticket_;
    window_ = std::move(next);
    if (!beforePublish()) {
      window_.reset();
      state_.store(empty, std::memory_order_release);
      return false;
    }
    state_.store(ticket_, std::memory_order_release);
    return true;
  }
  bool arm(std::uint64_t earliestNs, std::uint32_t rate, std::uint32_t frames) {
    return arm(earliestNs, rate, frames, []() noexcept { return true; });
  }

  // Control thread only. A partial window remains identifiable by count.
  // Never wait for a callback or free its storage from the audio thread.
  std::unique_ptr<Window> take(bool includePartial = false) noexcept {
    auto expected = state_.load(std::memory_order_relaxed);
    if (expected != complete && !(includePartial && expected >= firstTicket)) return {};
    if (!state_.compare_exchange_strong(expected, control, std::memory_order_acquire)) return {};
    auto result = std::move(window_);
    state_.store(empty, std::memory_order_release);
    return result;
  }

  bool idle() const noexcept { return state_.load(std::memory_order_relaxed) == empty; }
  bool finished() const noexcept { return state_.load(std::memory_order_acquire) == complete; }

  // One audio writer. The token remains on the callback stack. An early
  // return keeps an invalid entry instead of silently skipping a callback.
  class Writer {
    friend class CallbackWindow;
    CallbackWindow* owner_ = nullptr;
    explicit Writer(CallbackWindow* owner) noexcept : owner_(owner) {}
  public:
    Writer(const Writer&) = delete;
    Writer& operator=(const Writer&) = delete;
    ~Writer() {
      if (owner_) {
        auto& window = *owner_->window_;
        ++window.count;
        owner_->state_.store(window.count == window.target ? Ticket{complete} : owner_->ticket_,
                             std::memory_order_release);
      }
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
    if (expected < firstTicket) return Writer(nullptr);
    const std::uint64_t startNs = now();
    // A zero reading (the stop stamp) is refused before the window is touched. arm() never accepts zero, so it
    // could never start a block, and taking the writing state first would let a control-thread take() see nothing.
    if (!startNs) return Writer(nullptr);
    if (!state_.compare_exchange_strong(expected, writing, std::memory_order_acquire))
      return Writer(nullptr);
#if defined(T3K_TEST_WINDOW_HOOK)
    T3K_TEST_WINDOW_HOOK();  // Tests only: a synchronous observation point while the writer holds the window.
#endif
    if (startNs < window_->earliestNs) {
      state_.store(ticket_, std::memory_order_release);
      return Writer(nullptr);
    }
    window_->blocks[window_->count].startNs = startNs;
    return Writer(this);
  }
};

} // namespace t3k::a2
