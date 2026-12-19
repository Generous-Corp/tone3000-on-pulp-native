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
        inputs[0][i] = input(offset + i);
        inputs[1][i] = inputs[0][i];
      }
      converter_->ProcessBlock(inputs, outputs, static_cast<int>(count), callback);
      for (std::size_t i = 0; i < count; ++i) output(offset + i, outputs[0][i], outputs[1][i]);
    }
  }

private:
  using Converter = dsp::ResamplingContainer<float, 2, 12>;
  static constexpr std::size_t capacity = 256;
  std::unique_ptr<Converter> converter_;
  std::array<std::array<float, capacity>, 2> input_{}, output_{};
  std::size_t block_ = 0;
};

}  // namespace t3k
