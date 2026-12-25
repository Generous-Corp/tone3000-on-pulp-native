// Standalone CPU check for the host/chain boundary, independent of the plugin SDK.
#include "ChainRate.hpp"

#include <iostream>
#include <stdexcept>
#include <vector>

namespace {

struct Capture {
  std::vector<float> samples;
  int baseline;
};

Capture impulse(double rate, const std::vector<int>& partition, int delay, int at) {
  t3k::ChainRate converter;
  const auto maxFrames = *std::max_element(partition.begin(), partition.end());
  Capture capture{std::vector<float>(at + 8193), converter.prepare(rate, maxFrames)};
  std::vector<float> ring(delay);
  std::size_t cursor = 0;
  const auto delayed = [&](float value) {
    if (ring.empty()) return value;
    std::swap(value, ring[cursor]);
    cursor = (cursor + 1) % ring.size();
    return value;
  };
  std::size_t block = 0;
  for (std::size_t offset = 0; offset < capture.samples.size(); ++block) {
    const auto frames = std::min<std::size_t>(partition[block % partition.size()],
                                              capture.samples.size() - offset);
    const auto input = [&](std::size_t i) { return offset + i == std::size_t(at) ? .25f : 0.f; };
    if (t3k::ChainRate::needsConversion(rate)) {
      converter.process(frames, input,
          [&](const float* in, float* left, float* right, std::size_t count) {
            for (std::size_t i = 0; i < count; ++i) left[i] = right[i] = delayed(in[i]);
          },
          [&](std::size_t i, float left, float right) {
            if (left != right || !std::isfinite(left)) throw std::runtime_error("invalid stereo impulse");
            capture.samples[offset + i] = left;
          });
    } else {
      for (std::size_t i = 0; i < frames; ++i) capture.samples[offset + i] = delayed(input(i));
    }
    offset += frames;
  }
  return capture;
}

int peak(const Capture& capture) {
  const auto& samples = capture.samples;
  const auto it = std::max_element(samples.begin(), samples.end(),
      [](float a, float b) { return std::abs(a) < std::abs(b); });
  if (*it == 0) throw std::runtime_error("missing impulse");
  return static_cast<int>(it - samples.begin());
}

}  // namespace

int main() {
  const std::vector<std::vector<int>> partitions{{64}, {127}, {128}, {256}, {511}, {1, 31, 127, 256, 17}};
  for (const int rate : {44100, 48000, 96000}) {
    const int phases = rate == 44100 ? 147 : (rate == 96000 ? 2 : 1);
    for (int phase = -1; phase < phases; ++phase) {
      const int at = phase < 0 ? 0 : 4096 + phase;
      const auto cpu = impulse(rate, {128}, 0, at);
      if (phase < 0 && peak(cpu) != cpu.baseline) throw std::runtime_error("CPU latency mismatch");
      for (const int delay : {384, 768, 1152}) {
        const auto reference = impulse(rate, {128}, delay, at);
        const int increment = static_cast<int>(std::lround(delay * rate / 48000.0));
        const int error = peak(reference) - peak(cpu) - increment;
        const int tolerance = rate == 44100 && phase >= 0 ? 1 : 0;
        if (std::abs(error) > tolerance) {
          std::cerr << rate << " Hz, impulse at " << at << ", chain delay " << delay
                    << ", peak shift error " << error << " host frames\n";
          return 1;
        }
        for (const auto& partition : partitions) {
          const auto captured = impulse(rate, partition, delay, at);
          if (captured.baseline != cpu.baseline) throw std::runtime_error("partition changed PDC");
          for (std::size_t i = 0; i < captured.samples.size(); ++i) {
            if (std::abs(captured.samples[i] - reference.samples[i]) > 1e-6f) {
              std::cerr << rate << " Hz, impulse at " << at << ", chain delay " << delay
                        << ", partition starting at " << partition.front()
                        << ", phase-matched residual at frame " << i << '\n';
              return 1;
            }
          }
        }
      }
    }
    std::cout << rate << " Hz impulse and phase-matched partition checks passed\n";
  }
}
