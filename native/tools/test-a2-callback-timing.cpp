#include "A2CallbackTiming.hpp"
#include "ChainRate.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <stdexcept>

namespace {

struct CellExpectation {
  std::uint32_t rate;
  std::uint32_t host_frames;
  std::uint32_t callbacks_per_gap;
  std::uint32_t first_block_callback;
  std::uint32_t maximum_blocks;
};

constexpr std::array<CellExpectation, 9> expected_cells{
    CellExpectation{44'100, 32, 3, 3, 1},
    CellExpectation{44'100, 64, 1, 1, 1},
    CellExpectation{44'100, 128, 1, 0, 2},
    CellExpectation{48'000, 32, 4, 3, 1},
    CellExpectation{48'000, 64, 2, 1, 1},
    CellExpectation{48'000, 128, 1, 0, 1},
    CellExpectation{96'000, 32, 8, 7, 1},
    CellExpectation{96'000, 64, 4, 3, 1},
    CellExpectation{96'000, 128, 2, 1, 1},
};

void require(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

std::uint64_t floorCallbackGap(const CellExpectation& cell) {
  return static_cast<std::uint64_t>(cell.host_frames) * cell.callbacks_per_gap *
         1'000'000'000ULL / cell.rate;
}

std::uint32_t modelFramesForCallback(t3k::ChainRate& converter,
                                     const CellExpectation& cell) {
  if (!t3k::ChainRate::needsConversion(cell.rate)) return cell.host_frames;

  std::uint32_t model_frames = 0;
  converter.process(cell.host_frames,
      [](std::size_t) { return 0.0f; },
      [&](const float* input, float* left, float* right, std::size_t count) {
        model_frames += static_cast<std::uint32_t>(count);
        std::copy_n(input, count, left);
        std::copy_n(input, count, right);
      },
      [](std::size_t, float, float) {});
  return model_frames;
}

void checkRejectedInputs() {
  require(!t3k::a2::prepareCallbackTiming(0, 32), "offline rate was accepted");
  require(!t3k::a2::prepareCallbackTiming(44'100, 0), "offline buffer was accepted");
  require(!t3k::a2::prepareCallbackTiming(48'000, 256), "unknown buffer was accepted");
  require(!t3k::a2::prepareCallbackTiming(88'200, 128), "unknown rate was accepted");

  require(!t3k::a2::prepareCallbackTiming(48000.5, 64), "fractional host rate was rounded");
  require(!t3k::a2::prepareCallbackTiming(48000, 64, 44100), "different model rate was accepted");
  const auto prepared = t3k::a2::prepareCallbackTiming(48'000, 32);
  require(!prepared.beginCallback(0, 96, 32, 32).valid(),
          "unknown callback start was accepted");
  require(!prepared.beginCallback(100, 96, 32, 31).valid(),
          "changed host buffer was accepted");
  require(!prepared.beginCallback(100, 95, 33, 32).valid(),
          "too many model frames were accepted");
}

void checkMisalignments(const CellExpectation& cell, std::uint32_t model_frames) {
  const auto prepared = t3k::a2::prepareCallbackTiming(cell.rate, cell.host_frames);
  for (std::uint32_t offset = 0; offset < t3k::a2::model_quantum_frames; ++offset) {
    const auto expected = (offset + model_frames) / t3k::a2::model_quantum_frames;
    auto cursor = prepared.beginCallback(9'000, offset, model_frames, cell.host_frames);
    require(cursor.valid() == (expected != 0 && expected <= cell.maximum_blocks),
            "misaligned callback validity changed");
    for (std::uint32_t block = 0; block < expected; ++block) {
      const auto timing = cursor.next();
      require(timing.valid && timing.blocks_after == expected - block - 1,
              "misaligned blocks_after was wrong");
      require(timing.callback_start_ns == 9'000 &&
                  timing.min_callback_gap_ns == floorCallbackGap(cell) &&
                  timing.max_blocks_per_callback == cell.maximum_blocks,
              "misaligned timing fields changed");
    }
    require(!cursor.next().valid, "misaligned cursor returned an extra block");
  }
}

void checkCell(const CellExpectation& cell) {
  const auto prepared = t3k::a2::prepareCallbackTiming(cell.rate, cell.host_frames);
  require(prepared.valid && prepared.host_sample_rate == cell.rate &&
              prepared.host_block_frames == cell.host_frames,
          "prepared timing cell is missing");
  require(prepared.min_callback_gap_ns == floorCallbackGap(cell) &&
              prepared.max_blocks_per_callback == cell.maximum_blocks,
          "prepared timing cell has the wrong bound");

  t3k::ChainRate converter;
  converter.prepare(cell.rate, static_cast<int>(cell.host_frames));
  std::uint64_t accumulated_model_frames = 0;
  std::uint32_t observed_maximum = 0;
  std::uint32_t first_block_callback = 0;
  bool saw_block = false;
  std::uint32_t last = 0, shortest = UINT32_MAX;
  std::uint32_t multiple = 0;
  std::cout << cell.rate << '/' << cell.host_frames << " gap_ns=" << prepared.min_callback_gap_ns;

  // This covers the resampler's startup phase and a long sequence of callback
  // boundaries. The converter remains continuous across every host callback.
  for (std::uint32_t callback = 0; callback < 32768; ++callback) {
    const auto current_model_frames = modelFramesForCallback(converter, cell);
    require(current_model_frames <= prepared.maximum_model_frames,
            "conversion exceeded the callback bound");
    const auto start_ns = 1000000000ULL + static_cast<std::uint64_t>(callback) * cell.host_frames *
                          1'000'000'000ULL / cell.rate;
    const auto expected = static_cast<std::uint32_t>(
        (accumulated_model_frames % t3k::a2::model_quantum_frames +
         current_model_frames) /
        t3k::a2::model_quantum_frames);
    auto cursor = prepared.beginCallback(start_ns, accumulated_model_frames,
                                         current_model_frames, cell.host_frames);
    require(cursor.valid() == (expected != 0), "callback block count was rejected");
    if (expected != 0) {
      if (!saw_block) {
        first_block_callback = callback;
        saw_block = true;
      }
      else shortest = std::min(shortest, callback - last);
      last = callback;
      multiple += (expected == 2);
      observed_maximum = std::max(observed_maximum, expected);
    }
    for (std::uint32_t block = 0; block < expected; ++block) {
      const auto timing = cursor.next();
      require(timing.valid && timing.callback_start_ns == start_ns &&
                  timing.min_callback_gap_ns == prepared.min_callback_gap_ns &&
                  timing.max_blocks_per_callback == prepared.max_blocks_per_callback &&
                  timing.blocks_after == expected - block - 1,
              "callback timing cursor returned the wrong block metadata");
    }
    require(!cursor.valid() && !cursor.next().valid, "callback timing cursor returned too many blocks");
    accumulated_model_frames += current_model_frames;
  }

  std::cout << " first=" << first_block_callback << " minimum=" << shortest << " maximum=" <<
      observed_maximum << " double=" << multiple << " frames=" << accumulated_model_frames << std::endl;
  require(shortest == cell.callbacks_per_gap, "wrong measured minimum callbacks between emitted blocks");
  require(saw_block && first_block_callback == cell.first_block_callback,
          "first model block arrived at the wrong callback");
  require(observed_maximum == cell.maximum_blocks,
          "long callback train found the wrong maximum block count");
  checkMisalignments(cell, prepared.maximum_model_frames);
  if (cell.rate == 44100) checkMisalignments(cell, prepared.maximum_model_frames - 1);
}

} // namespace

int main() try {
  checkRejectedInputs();
  for (const auto& cell : expected_cells) checkCell(cell);
  std::cout << "A2 callback timing: 9 cells, startup, misalignment, and long-train checks passed\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
