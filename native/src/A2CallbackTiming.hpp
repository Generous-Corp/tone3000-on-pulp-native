#pragma once

#include <algorithm>
#include <cstdint>

namespace t3k::a2 {

inline constexpr std::uint32_t model_quantum_frames = 128;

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
    if (!valid_ || blocks_remaining_ == 0) return {};
    return {true, callback_start_ns_, min_callback_gap_ns_, --blocks_remaining_,
            max_blocks_per_callback_};
  }

  constexpr bool valid() const noexcept { return valid_ && blocks_remaining_ != 0; }

private:
  friend struct PreparedCallbackTiming;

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
  std::uint32_t max_blocks_per_callback_ = 0;
};

struct PreparedCallbackTiming {
  bool valid = false;
  std::uint32_t host_sample_rate = 0;
  std::uint32_t host_block_frames = 0;
  std::uint64_t min_callback_gap_ns = 0;
  std::uint32_t max_blocks_per_callback = 0;

  std::uint32_t maximum_model_frames = 0;

  constexpr explicit operator bool() const noexcept { return valid; }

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

// The model runs at 48 kHz in quanta of 128 samples. Use the minimum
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
          (numerator + hostRate - 1) / hostRate};
}

} // namespace t3k::a2
