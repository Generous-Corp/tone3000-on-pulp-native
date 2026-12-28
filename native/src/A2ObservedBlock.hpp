#pragma once

#include "A2Host.hpp"
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>

namespace t3k::a2 {

// The audio writer never wakes the control worker. Check promptly on a
// new request, then bound the idle cost even if no valid shape arrives.
class ObservationBackoff {
public:
  constexpr std::chrono::milliseconds next() noexcept {
    const auto delay = delay_;
    if (delay_ < std::chrono::milliseconds(960)) delay_ *= 2;
    return delay;
  }

private:
  std::chrono::milliseconds delay_{15};
};

// PrepareContext gives allocation limits. A plugin has no promise about the
// next block, even if its maximum happens to be a calibrated size.
class ObservedBlock {
public:
  static constexpr std::array sizes{32, 64, 128};
  using Token = std::uint64_t;
  static_assert(std::atomic<Token>::is_always_lock_free);

  static constexpr int frames(Token value) noexcept { return static_cast<int>(value & 255); }
  Token current() const noexcept {
    const auto value = confirmed_.load(std::memory_order_acquire);
    return value & invalid ? 0 : value & ~publishing;
  }

  // Claim the exact generation before installing its prepared rig. A reset
  // can still invalidate delivery immediately. The audio writer never waits
  // and cannot install a successor generation until publication is complete.
  bool publishIfCurrent(Token expected, auto publish) {
    if (!expected || (expected & (publishing | invalid))) return false;
    const auto claimed = expected | publishing;
    if (!confirmed_.compare_exchange_strong(expected, claimed, std::memory_order_acq_rel))
      return false;
    struct Release {
      std::atomic<Token>& value;
      ~Release() { value.fetch_and(~publishing, std::memory_order_release); }
    } release{confirmed_};
    publish();
    return true;
  }

  // Prepare/release with rendering stopped, or the sole audio writer.
  void reset() noexcept {
    previous_ = repeats_ = 0;
    confirmed_.fetch_or(invalid, std::memory_order_release);
  }

  // A clean run avoids arming a stream on a final partial callback or a
  // single automation slice. Every actual callback is still checked by Host.
  Token observe(int count, bool continuous) noexcept {
    if (!continuous || (count != 32 && count != 64 && count != 128)) {
      if (previous_) reset();
      return 0;
    }
    if (count != previous_) {
      reset();
      previous_ = count;
    }
    if (repeats_ < 4 && ++repeats_ == 4) {
      // A fresh generation distinguishes a return to the same size while
      // the control thread was preparing an earlier observation.
      auto before = confirmed_.load(std::memory_order_acquire);
      const Token next = (++sequence_ << 8) | static_cast<Token>(count);
      if ((before & publishing) ||
          !confirmed_.compare_exchange_strong(before, next, std::memory_order_acq_rel)) {
        --repeats_;  // Retry on the next matching callback.
        return 0;
      }
    }
    return current();
  }

private:
  // The low byte stores 32, 64 or 128. Its two low bits are always free.
  static constexpr Token publishing = 1, invalid = 2;
  static_assert([] { for (auto size : sizes) if (size & (publishing | invalid)) return false; return true; }());
  int previous_ = 0, repeats_ = 0;
  Token sequence_ = 0;
  std::atomic<Token> confirmed_{0};
};

// CPU eligibility is evaluated at preparation, with no lease or submission.
// The editor can then select the observed row without touching playing DSP.
struct HostCells {
  std::array<StageStatus, ObservedBlock::sizes.size()> cells{};
  bool any = false;
  bool measured = false;
  // The rig budgets delay before the host confirms a size. Actual
  // provider starts must still acquire their process-wide lease.
  bool hasCapacity = true;

  StageStatus select(ObservedBlock::Token token, StageStatus status) const noexcept {
    if (!measured) return status;
    for (std::size_t i = 0; i < cells.size(); ++i)
      if (ObservedBlock::sizes[i] == ObservedBlock::frames(token)) return cells[i];
    status.eligible = false;
    status.reason = "waiting_host_shape";
    status.explanation = explainA2Gpu(status.reason);
    return status;
  }
};

} // namespace t3k::a2
