// Standalone CPU check for the host/chain boundary, independent of the plugin SDK.
#include "ChainRate.hpp"

#include <iostream>
#include <numbers>
#include <numeric>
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
  // A dropped phase still leaves nonzero sinc roundoff.
  if (std::abs(*it) < .1f) throw std::runtime_error("missing or attenuated impulse");
  return static_cast<int>(it - samples.begin());
}

void check96Impulse(const Capture& capture, int index, int at, int delay) {
  const auto& samples = capture.samples;
  const double area = std::accumulate(samples.begin(), samples.end(), 0.0);
  const double energy = std::inner_product(samples.begin(), samples.end(), samples.begin(), 0.0);
  // A .25 impulse band-limited to half the host bandwidth keeps its area,
  // with peak ~.125 and energy ~.03125. Allow for the transition band.
  if (capture.baseline != 76 || index != at + capture.baseline + 2 * delay ||
      samples[index] < .11f || samples[index] > .13f ||
      energy < .027 || energy > .033 || std::abs(area - .25) > .001) {
    std::cerr << "96 kHz impulse at " << at << ", chain delay " << delay
              << ", PDC " << capture.baseline << ", peak " << samples[index]
              << " at " << index << ", energy " << energy << ", area " << area << '\n';
    throw std::runtime_error("incorrect 96 kHz impulse response");
  }
}

// Measure at the input to the nonlinear chain. Filtering the return path
// cannot remove an alias once it has entered the model.
double chainGain(int frequency) {
  t3k::ChainRate converter;
  converter.prepare(96000, 127);
  constexpr int warmup = 480, window = 960;  // 10 ms settling, then 20 ms of whole periods.
  int frame = 0;
  double energy = 0;
  converter.process(4096,
      [=](std::size_t i) {
        return static_cast<float>(std::sin(2 * std::numbers::pi * frequency * i / 96000.0));
      },
      [&](const float* in, float* left, float* right, std::size_t count) {
        for (std::size_t i = 0; i < count; ++i, ++frame) {
          if (frame >= warmup && frame < warmup + window)
            energy += static_cast<double>(in[i]) * in[i];
          left[i] = right[i] = in[i];
        }
      },
      [](std::size_t, float, float) {});
  if (frame < warmup + window) throw std::runtime_error("incomplete chain measurement");
  return std::sqrt(2 * energy / window);
}

void check96Bands() {
  double worstAlias = 0;
  for (int frequency = 1000; frequency <= 20000; frequency += 1000) {
    const double pass = chainGain(frequency);
    const double alias = chainGain(48000 - frequency);
    if (!(std::abs(pass - 1) < .001 && alias < pass * .0001)) {
      std::cerr << frequency << " Hz gain " << pass << ", " << 48000 - frequency
                << " Hz folded gain " << alias << '\n';
      throw std::runtime_error("96 kHz passband or alias rejection failed");
    }
    worstAlias = std::max(worstAlias, alias / pass);
  }
  std::cout << "96 kHz worst folded gain relative to passband: "
            << 20 * std::log10(worstAlias) << " dB\n";
}

}  // namespace

int main() try {
  check96Bands();
  const std::vector<std::vector<int>> partitions{
      {1}, {64}, {127}, {128}, {256}, {511}, {1, 31, 127, 256, 17}};
  for (const int rate : {44100, 48000, 96000}) {
    std::vector<int> positions{0, 4096};
    if (rate == 44100) {
      for (int phase = 1; phase < 147; ++phase) positions.push_back(4096 + phase);
    } else if (rate == 96000) {
      positions.insert(positions.end(), {1, 4097, 9600, 9601, 47997, 95999});
    }
    for (const int at : positions) {
      int cpuPeak = 0;
      for (const int delay : {0, 384, 768, 1152}) {
        const auto reference = impulse(rate, {128}, delay, at);
        const int index = peak(reference);
        if (delay == 0) {
          cpuPeak = index;
          if (at == 0 && index != reference.baseline) throw std::runtime_error("CPU latency mismatch");
        }
        if (rate == 96000) check96Impulse(reference, index, at, delay);
        const int increment = static_cast<int>(std::lround(delay * rate / 48000.0));
        const int error = index - cpuPeak - increment;
        const int tolerance = rate == 44100 && at != 0 ? 1 : 0;
        if (std::abs(error) > tolerance) {
          std::cerr << rate << " Hz, impulse at " << at << ", chain delay " << delay
                    << ", peak shift error " << error << " host frames\n";
          return 1;
        }
        for (const auto& partition : partitions) {
          const auto captured = impulse(rate, partition, delay, at);
          if (captured.baseline != reference.baseline) throw std::runtime_error("partition changed PDC");
          for (std::size_t i = 0; i < captured.samples.size(); ++i) {
            if (std::abs(captured.samples[i] - reference.samples[i]) > (rate == 96000 ? 0.f : 1e-6f)) {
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
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
