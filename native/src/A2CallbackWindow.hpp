#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>

namespace t3k::a2 {

// One explicitly requested interval for one processor. No audio samples,
// model data or account information. Retain original clock readings even
// for a failed window. The host schedule is a separate input to verification.
class CallbackWindow {
public:
  struct Delivery {
    std::uint64_t gpuBlocks = 0;
    std::uint64_t fallbackBlocks = 0;
    std::uint64_t dropouts = 0;
    bool live = false;
    bool protectedAudio = false;
  };

  struct Block {
    std::uint64_t startNs = 0;
    std::uint64_t endNs = 0;
    std::int64_t hostTimeNs = 0;
    std::int64_t position = 0;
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
  enum class State : unsigned { idle, control, armed, writing, complete };
  static_assert(std::atomic<State>::is_always_lock_free);
  std::atomic<State> state_{State::idle};
  std::unique_ptr<Window> window_;

public:
  // Control thread. Allocate and touch all storage before publishing it.
  bool arm(std::uint64_t earliestNs, std::uint32_t rate, std::uint32_t frames) {
    if (!earliestNs || (rate != 44100 && rate != 48000 && rate != 96000) ||
        (frames != 32 && frames != 64 && frames != 128)) return false;
    auto next = std::make_unique<Window>();
    next->earliestNs = earliestNs;
    next->rate = rate;
    next->frames = frames;
    next->target = rate == 44100 ? capacity : 512;
    State expected = State::idle;
    if (!state_.compare_exchange_strong(expected, State::control, std::memory_order_acquire)) return false;
    window_ = std::move(next);
    state_.store(State::armed, std::memory_order_release);
    return true;
  }

  // Control thread only. A partial window remains identifiable by count.
  // Never wait for a callback or free its storage from the audio thread.
  std::unique_ptr<Window> take(bool includePartial = false) noexcept {
    auto expected = state_.load(std::memory_order_relaxed);
    if (expected != State::complete && !(includePartial && expected == State::armed)) return {};
    if (!state_.compare_exchange_strong(expected, State::control, std::memory_order_acquire)) return {};
    auto result = std::move(window_);
    state_.store(State::idle, std::memory_order_release);
    return result;
  }

  bool idle() const noexcept { return state_.load(std::memory_order_relaxed) == State::idle; }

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
        owner_->state_.store(window.count == window.target ? State::complete : State::armed,
                             std::memory_order_release);
      }
    }
    explicit operator bool() const noexcept { return owner_ != nullptr; }
    Block& block() const noexcept {
      auto& window = *owner_->window_;
      return window.blocks[window.count];
    }
  };

  bool requested() const noexcept { return state_.load(std::memory_order_relaxed) == State::armed; }
  Writer begin(std::uint64_t startNs) noexcept {
    State expected = State::armed;
    if (!state_.compare_exchange_strong(expected, State::writing, std::memory_order_acquire))
      return Writer(nullptr);
    if (startNs < window_->earliestNs) {
      state_.store(State::armed, std::memory_order_release);
      return Writer(nullptr);
    }
    window_->blocks[window_->count].startNs = startNs;
    return Writer(this);
  }
};

} // namespace t3k::a2
