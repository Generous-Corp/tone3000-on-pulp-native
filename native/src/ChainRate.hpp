#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <memory>
#include <numbers>

// Compatibility constants required by the pinned standalone DSP header.
namespace iplug {
inline constexpr double PI = std::numbers::pi_v<double>;
}
#define DEFAULT_BLOCK_SIZE 1024
#include <ResamplingContainer.h>
#undef DEFAULT_BLOCK_SIZE

namespace t3k {

class ChainRate {
public:
  static constexpr double baseRate = 48000.0;

  static bool needsConversion(double rate) noexcept {
    return rate != baseRate && rate >= 4000.0 && rate <= 400000.0;
  }

  static double processingRate(double rate) noexcept {
    return needsConversion(rate) ? baseRate : rate;
  }

  int prepare(double rate, int maxFrames) {
    filter96_ = rate == 2 * baseRate;
    if (!needsConversion(rate)) {
      converter_.reset();
      return 0;
    }
    block_ = static_cast<std::size_t>(std::clamp(maxFrames, 1, static_cast<int>(capacity)));
    // This dependency lazily initializes tables shared by all instances.
    // C++ serializes the first initialization even if two hosts prepare at once.
    static const bool initialized = [] {
      const auto warmup = std::make_unique<Converter::LanczosResampler>(baseRate, baseRate);
      return true;
    }();
    (void) initialized;
    auto makeConverter = [&] {
      auto converter = std::make_unique<Converter>(baseRate);
      // Reserve room for the dependency's own silence prefill, even when a
      // host advertises a callback smaller than that prefill.
      converter->Reset(rate, static_cast<int>(capacity));
      halfBand_ = {};  // Start both the latency probe and playback with silence.
      return converter;
    };
    converter_ = makeConverter();
    const auto probeFrames = static_cast<std::size_t>(converter_->GetLatency()) + 2 * capacity;
    float peak = 0.0f;
    int latency = 0;
    process(probeFrames, [](std::size_t frame) { return frame == 0 ? 1.0f : 0.0f; },
            [](const float* input, float* left, float* right, std::size_t count) {
              std::copy_n(input, count, left);
              std::copy_n(input, count, right);
            },
            [&](std::size_t frame, float left, float) {
              if (std::abs(left) > peak) {
                peak = std::abs(left);
                latency = static_cast<int>(frame);
              }
            });
    converter_ = makeConverter();
    return latency;
  }

  template<typename Input, typename Render, typename Output>
  void process(std::size_t frames, Input input, Render render, Output output) {
    auto renderBase = [&](float** in, float** out, int count) {
      render(in[0], out[0], out[1], static_cast<std::size_t>(count));
    };
    // std::function construction from reference_wrapper does not allocate.
    // The converter calls it synchronously and never retains it.
    const Converter::BlockProcessFunc callback(std::ref(renderBase));
    float* inputs[]{input_[0].data(), input_[1].data()};
    float* outputs[]{output_[0].data(), output_[1].data()};
    for (std::size_t offset = 0; offset < frames; offset += block_) {
      const auto count = std::min(block_, frames - offset);
      for (std::size_t i = 0; i < count; ++i) {
        const float sample = input(offset + i);
        inputs[0][i] = filter96_ ? halfBand_.push(sample) : sample;
        inputs[1][i] = inputs[0][i];
      }
      converter_->ProcessBlock(inputs, outputs, static_cast<int>(count), callback);
      for (std::size_t i = 0; i < count; ++i) output(offset + i, outputs[0][i], outputs[1][i]);
    }
  }

private:
  // At exactly 2:1, Lanczos evaluates its unscaled sinc at integer offsets,
  // selecting every other input sample. Low-pass the mono signal first.
  // The causal 63-tap FIR adds 31 host frames to the real 45-frame round
  // trip. Both phases now peak at 76 (the old near-null probe reported 44).
  struct HalfBand {
    // Symmetric pairs at offsets 1, 3, ..., 31. Other taps are zero except
    // the 0.5 center. Designed with scipy.signal.remez(63, [0,20,28,48],
    // [1,0], fs=96, grid_density=64)[32::2], scaled to sum to 0.25 for unity DC.
    static constexpr std::array<float, 16> pairs{
        0.317161173f, -0.102643028f, 0.0580349006f, -0.0378908105f,
        0.02610345f, -0.0183054544f, 0.0128220189f, -0.00886160042f,
        0.00598613871f, -0.00391832599f, 0.00246248557f, -0.00146915368f,
        0.00081936497f, -0.000416986324f, 0.000185411118f, -6.9579808e-05f};
    std::array<float, 64> history{};
    std::size_t cursor = 0;

    float push(float sample) noexcept {
      history[cursor] = sample;
      const auto center = cursor + history.size() - 31;
      float result = 0.5f * history[center % history.size()];
      for (std::size_t i = 0; i < pairs.size(); ++i) {
        const auto offset = 2 * i + 1;
        result += pairs[i] * (history[(center - offset) % history.size()] +
                              history[(center + offset) % history.size()]);
      }
      cursor = (cursor + 1) % history.size();
      return result;
    }
  };

  bool filter96_ = false;
  HalfBand halfBand_;
  using Converter = dsp::ResamplingContainer<float, 2, 12>;
  static constexpr std::size_t capacity = 256;
  std::unique_ptr<Converter> converter_;
  std::array<std::array<float, capacity>, 2> input_{}, output_{};
  std::size_t block_ = 0;
};

}  // namespace t3k
