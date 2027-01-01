#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace t3k::a2 {

inline constexpr std::uint32_t model_quantum_frames = 128;

// One step of the continuous-phase rule for a single fixed-rate converter. The clock advances `step` (model
// frames * host Hz) per host callback and each model quantum delivered costs `quantum`. The remaining phase must
// stay inside [0, quantum): equivalently one initial phase p gives delivered(k) = floor((p + k * step) / quantum)
// for every cumulative prefix k. `begin` and `end` start at 0 and `quantum`. Returns false once no phase remains.
// Shared by the callback schedule and by the four-lane capture's raw-row check.
[[nodiscard]] constexpr bool advanceContinuousPhase(std::int64_t& begin, std::int64_t& end, std::int64_t step,
                                                    std::int64_t quantum, std::int64_t blocks) noexcept {
  const auto shift = step - blocks * quantum;
  begin = std::max<std::int64_t>(0, begin + shift);
  end = std::min(quantum, end + shift);
  return begin < end;
}

struct CallbackTiming {
  bool valid = false;
  std::uint64_t callback_start_ns = 0;
  std::uint64_t min_callback_gap_ns = 0;
  std::uint32_t blocks_after = 0;
  std::uint32_t max_blocks_per_callback = 0;
};

class CallbackTimingCursor {
public:
  constexpr CallbackTiming next() noexcept {
    if (!valid()) return {};
    return {true, callback_start_ns_, min_callback_gap_ns_, --blocks_remaining_,
            max_blocks_per_callback_};
  }

  constexpr bool valid() const noexcept { return valid_ && blocks_remaining_ > after_slice_; }

private:
  friend struct PreparedCallbackTiming;
  friend class CallbackSchedule;

  constexpr CallbackTimingCursor() noexcept = default;

  constexpr CallbackTimingCursor(std::uint64_t callback_start_ns,
                                 std::uint64_t min_callback_gap_ns,
                                 std::uint32_t blocks_remaining,
                                 std::uint32_t max_blocks_per_callback) noexcept
      : valid_(true),
        callback_start_ns_(callback_start_ns),
        min_callback_gap_ns_(min_callback_gap_ns),
        blocks_remaining_(blocks_remaining),
        max_blocks_per_callback_(max_blocks_per_callback) {}

  bool valid_ = false;
  std::uint64_t callback_start_ns_ = 0;
  std::uint64_t min_callback_gap_ns_ = 0;
  std::uint32_t blocks_remaining_ = 0;
  std::uint32_t after_slice_ = 0;
  std::uint32_t max_blocks_per_callback_ = 0;
};

struct PreparedCallbackTiming {
  bool valid = false;
  std::uint32_t host_sample_rate = 0;
  std::uint32_t host_block_frames = 0;
  std::uint64_t min_callback_gap_ns = 0;
  std::uint32_t max_blocks_per_callback = 0;

  std::uint32_t maximum_model_frames = 0;
  // Lower bound on every outer gap, including callbacks that submit no quantum.
  // Only the (usually longer) minimum gap between submitting callbacks
  // travels with each block.
  std::uint64_t steady_callback_gap_ns = 0;

  constexpr explicit operator bool() const noexcept { return valid; }

  // Older SDKs can still exercise the nominal dispatch diagnostics. Measured
  // admission requires a writable steady gap as well as the submitting gap.
  template <class Setup>
  constexpr bool applyTo(Setup& setup) const noexcept {
    setup.host_sample_rate = host_sample_rate;
    setup.host_block_size = host_block_frames;
    setup.min_callback_gap_ns = min_callback_gap_ns;
    setup.max_blocks_per_callback = max_blocks_per_callback;
    if constexpr (requires { setup.steady_callback_gap_ns = steady_callback_gap_ns; }) {
      setup.steady_callback_gap_ns = steady_callback_gap_ns;
      return valid && setup.steady_callback_gap_ns == steady_callback_gap_ns &&
             setup.min_callback_gap_ns == min_callback_gap_ns;
    }
    return false;
  }

  // accumulated_model_frames is the model-frame count before this callback
  // (its position modulo the quantum also suffices). current_model_frames is the total model frames received by
  // this callback. The caller advances accumulated_model_frames after it has
  // consumed the returned cursor. Every block from one cursor has the same
  // callback_start_ns, gap, and maximum.
  constexpr CallbackTimingCursor beginCallback(std::uint64_t callback_start_ns,
                                               std::uint64_t accumulated_model_frames,
                                               std::uint32_t current_model_frames,
                                               std::uint32_t actual_host_block_frames) const noexcept {
    if (!valid || callback_start_ns == 0 ||
        actual_host_block_frames != host_block_frames ||
        current_model_frames == 0 || current_model_frames > maximum_model_frames) {
      return {};
    }

    const auto available_frames =
        static_cast<std::uint64_t>(accumulated_model_frames % model_quantum_frames) +
        current_model_frames;
    const auto block_count =
        static_cast<std::uint32_t>(available_frames / model_quantum_frames);
    if (block_count == 0 || block_count > max_blocks_per_callback) return {};

    return CallbackTimingCursor(callback_start_ns, min_callback_gap_ns, block_count,
                                max_blocks_per_callback);
  }
};

// Model blocks between a submission and the callback that needs its result.
// The provider setup, the timing window, the release tools and the evidence
// checker all use this one lead. The calibration record does not contain it:
// a record only fixes the slots, so the same record covers any lead.
inline constexpr std::uint32_t a2LeadBlocks = 5;

// Nominal envelope only. The model runs at 48 kHz in quanta of 128 samples.
// Use the minimum
// distance between host callbacks that produce a quantum, even if most gaps
// are longer. At 44.1 kHz a 128-frame callback can produce two quanta.
// Pulp owns the delivery budget and lead. This calculation only describes
// the input schedule, which is independent of the number of delayed blocks.
constexpr PreparedCallbackTiming prepareCallbackTiming(double rate,
                                                        std::uint32_t hostFrames,
                                                        double modelRate = 48000.0) noexcept {
  if ((rate != 44100.0 && rate != 48000.0 && rate != 96000.0) ||
      (hostFrames != 32 && hostFrames != 64 && hostFrames != 128) || modelRate != 48000.0)
    return {};
  const auto hostRate = static_cast<std::uint32_t>(rate);
  const auto numerator = hostFrames * 48000u;
  const auto denominator = hostRate * model_quantum_frames;
  const auto callbacks = std::max(1u, denominator / numerator);
  const auto gap = 1'000'000'000ULL * callbacks * hostFrames / hostRate;
  return {true, hostRate, hostFrames, gap, (numerator + denominator - 1) / denominator,
          (numerator + hostRate - 1) / hostRate, 1'000'000'000ULL * hostFrames / hostRate};
}

// Choose a lower bound strictly inside the measured window. A calibration
// covers GPU service, while the worker also spends time reaching submission.
// All durations are per instance. The caller supplies the slower measured
// GPU time for one and four streams and the measured submission allowance.
struct MeasuredTiming {
  std::uint64_t worst_delivery_us = 0;
  std::uint64_t submission_allowance_ns = 0;
  std::uint64_t shortest_host_gap_ns = 0;
};

constexpr PreparedCallbackTiming measuredCallbackTiming(double rate, std::uint32_t frames,
                                                         double modelRate, std::uint32_t lead,
                                                         MeasuredTiming observed) noexcept {
  auto cell = prepareCallbackTiming(rate, frames, modelRate);
  if (!cell || !observed.worst_delivery_us || !observed.submission_allowance_ns ||
      !observed.shortest_host_gap_ns || lead != a2LeadBlocks) return {};
  const auto high = std::min(cell.steady_callback_gap_ns, observed.shortest_host_gap_ns);
  const auto brought = frames * 48000u;
  const auto needed = cell.host_sample_rate * model_quantum_frames;
  const auto callbacks = lead * needed / brought;
  const auto available = callbacks * high;
  // Bound inputs before adding the 20% provider reserve or rounding up.
  if (observed.submission_allowance_ns >= available ||
      observed.worst_delivery_us > (available - observed.submission_allowance_ns) / 1200) return {};
  const auto required = observed.worst_delivery_us * 1200 + observed.submission_allowance_ns;
  const auto low = (required + callbacks - 1) / callbacks;
  if (low + 1 >= high) return {};
  cell.steady_callback_gap_ns = low + (high - low) / 2;
  cell.min_callback_gap_ns = cell.steady_callback_gap_ns * std::max(1u, needed / brought);
  return cell;
}

struct EarlyCallback {
  std::uint32_t observed_ns = 0;
  std::uint32_t required_ns = 0;
};

// One schedule per prepared node. The stage reports the remaining converted
// frames on every slice, including slices that complete no quantum.
class CallbackSchedule {
public:
  CallbackSchedule() = default;
  explicit CallbackSchedule(PreparedCallbackTiming cell) noexcept : cell_(cell) {}

  bool beginCallback(std::uint64_t start, std::size_t frames, bool realtime) noexcept {
    // A retained downstream stage can lose a whole render to a newly priming
    // upstream stage. Never resume an in-flight stream across that hole.
    if (stopped_ || !cell_ || !realtime || frames != cell_.host_block_frames ||
        start <= start_ || remaining_ || (started_ && !sliced_)) {
      stopped_ = true;
      return false;
    }
    if (start_ && early(start - start_, cell_.steady_callback_gap_ns)) return false;
    if (!started_ && start_) startupPadding_ = true;
    start_ = start;
    sliced_ = false;
    return true;
  }

  // The cursor yields exactly the blocks closed by this slice. Each timing
  // still counts down to the end of the entire outer callback.
  CallbackTimingCursor slice(std::size_t pending, std::size_t count, std::size_t remaining,
                             bool continuingReserve = false) noexcept {
    // A promoted CPU reserve can reveal a nonzero converter phase on its first
    // audio-thread slice. Adopt that inherited phase once, then enforce the
    // usual continuity check for every later slice.
    const bool inheritedPhase = continuingReserve && !started_ && !sliced_;
    if (stopped_ || !start_ || !count || count > remaining || pending >= model_quantum_frames ||
        remaining > cell_.maximum_model_frames || (!inheritedPhase && pending != pending_) ||
        (sliced_ ? remaining != remaining_ : !acceptPhase(pending, remaining))) {
      stopped_ = true;
      return {};
    }
    started_ = sliced_ = true;
    remaining_ = remaining - count;
    pending_ = (pending + count) % model_quantum_frames;
    if (pending + count < model_quantum_frames) return {};
    // Two quanta in the same callback share a start. Check the wider
    // submission gap exactly once when the first one becomes due.
    if (lastDispatch_ && lastDispatch_ != start_ &&
        early(start_ - lastDispatch_, cell_.min_callback_gap_ns)) return {};
    lastDispatch_ = start_;
    auto cursor = cell_.beginCallback(start_, pending, static_cast<std::uint32_t>(remaining),
                                      cell_.host_block_frames);
    const auto due = static_cast<std::uint32_t>((pending + count) / model_quantum_frames);
    if (!cursor.valid() || due > cursor.blocks_remaining_) {
      stopped_ = true;
      return {};
    }
    cursor.after_slice_ = cursor.blocks_remaining_ - due;
    return cursor;
  }

  bool stopped() const noexcept { return stopped_; }
  EarlyCallback earlyCallback() const noexcept { return early_; }

private:
  bool early(std::uint64_t elapsed, std::uint64_t required) noexcept {
    if (elapsed >= required) return false;
    // Both fit in 32 bits. The largest prepared gap is under 3 ms.
    early_ = {static_cast<std::uint32_t>(elapsed), static_cast<std::uint32_t>(required)};
    stopped_ = true;
    return true;
  }

  // Intersect the possible phases of a single fixed-rate clock. Advance
  // once per outer callback, subtracting every block whose last frame is in
  // it. A delayed block followed by catch-up can meet both local limits but
  // cannot keep the phase in [0, quantum). Units are model frames * host Hz.
  bool acceptPhase(std::size_t pending, std::size_t frames) noexcept {
    const std::int64_t step = cell_.host_block_frames * 48000u;
    const std::int64_t quantum = cell_.host_sample_rate * model_quantum_frames;
    const auto blocks = static_cast<std::int64_t>((pending + frames) / model_quantum_frames);
    const auto minimum = static_cast<std::size_t>(step / cell_.host_sample_rate);
    if (started_ && frames < minimum) return false;
    if (!started_) {
      phaseEnd_ = quantum;
      // Serial padding can trim the first visible render to a legal
      // floor length. No previous block is in flight. Start with an
      // unconstrained phase after that render, even if it dispatched one
      // quantum. Every later render must take a full converter step.
      if (startupPadding_ || frames < minimum || !blocks) return true;
    }
    return advanceContinuousPhase(phaseBegin_, phaseEnd_, step, quantum, blocks);
  }

  PreparedCallbackTiming cell_{};
  EarlyCallback early_{};
  std::uint64_t start_ = 0, lastDispatch_ = 0;
  std::int64_t phaseBegin_ = 0, phaseEnd_ = 0;
  std::size_t remaining_ = 0, pending_ = 0;
  bool started_ = false, sliced_ = false, startupPadding_ = false, stopped_ = false;
};

} // namespace t3k::a2
