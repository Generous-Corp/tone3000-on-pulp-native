#pragma once

#include <pulp/audio/impulse_response.hpp>
#include <pulp/audio/wav_decoder.hpp>
#include <pulp/runtime/log.hpp>
#include <pulp/signal/convolver.hpp>
#include <pulp/signal/fir_filter.hpp>
#include <pulp/signal/biquad.hpp>

#include "DistributedIrTail.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <span>
#include <stdexcept>
#include <vector>

namespace t3k {

class CabinetStage {
public:
  void load(std::span<const uint8_t> bytes) {
    const auto info = pulp::audio::inspect_wav(bytes);
    if (!info || info->sample_rate < pulp::audio::kMinIrSampleRate ||
        info->sample_rate > pulp::audio::kMaxIrSampleRate || (info->num_channels != 1 && info->num_channels != 2) ||
        info->truncated || info->num_frames == 0)
      throw std::runtime_error("Expected a complete mono or stereo IR WAV at a supported sample rate");
    auto ir = pulp::audio::decode_wav(bytes);
    if (!ir || ir->empty())
      throw std::runtime_error("Could not decode the cabinet WAV");

    const auto frames = std::min(ir->channels.front().size(),
                                 static_cast<std::size_t>(info->sample_rate) * maximumSeconds);
    const auto ratio = static_cast<double>(info->sample_rate) / chainRate;
    const auto aboveTrimFloor = [](float x) { return std::abs(x) >= 0.0001f; };
    double energy = 0.0;
    std::size_t start = frames;
    std::size_t end = 0;
    for (const auto& channel : ir->channels) {
      const auto stop = channel.begin() + frames;
      for (auto sample = channel.begin(); sample != stop; ++sample) {
        if (!std::isfinite(*sample)) throw std::runtime_error("IR WAV contains nonfinite samples");
        energy += static_cast<double>(*sample) * *sample;
      }
      const auto first = std::find_if(channel.begin(), stop, aboveTrimFloor);
      if (first != stop) {
        const auto last = std::find_if(std::make_reverse_iterator(stop), channel.rend(), aboveTrimFloor).base();
        start = std::min(start, static_cast<std::size_t>(first - channel.begin()));
        end = std::max(end, static_cast<std::size_t>(last - channel.begin()));
      }
    }

    // Loading changes the tail shape. Keep all processing out of the old
    // players until both channels have prepared the replacement kernels.
    active_ = false;
    stereo_ = ir->channels.size() == 2;
    for (std::size_t channel = 0; channel < ir->channels.size(); ++channel) {
      const std::span samples(ir->channels[channel].data(), frames);
      kernels_[channel] = start < end ? resample(samples.subspan(start, end - start), ratio)
                                     : std::vector<float>{0.0f};
    }
    if (!stereo_) kernels_[1].clear();
    isLong_ = kernels_[0].size() > static_cast<std::size_t>(chainRate);
    const double kernelEnergy = energy * ratio;
    normalization_ = kernelEnergy > 0.0
        ? static_cast<float>(std::clamp(1.0 / std::sqrt(kernelEnergy), std::pow(10.0, -48.0 / 20.0), 1.0))
        : 1.0f;
  }

  void prepare(double rate, bool useStereo = true) {
    active_ = false;
    if (kernels_[0].empty()) return;
    if (rate != chainRate) {
      pulp::runtime::log_warn("IR bypassed: preview requires 48 kHz audio, host is at {} Hz", rate);
      return;
    }
    players_[0].prepare(kernels_[0], isLong_);
    stereoPlayback_ = stereo_ && useStereo;
    players_[1].prepare(kernels_[stereoPlayback_ ? 1 : 0], isLong_);
    active_ = true;
  }

  [[nodiscard]] bool stereo() const noexcept { return active_ && stereoPlayback_; }
  [[nodiscard]] bool hasStereoKernel() const noexcept { return stereo_; }
  [[nodiscard]] bool active() const noexcept { return active_; }
  [[nodiscard]] float defaultMix() const noexcept { return isLong_ ? 0.5f : 1.0f; }

  float process(float sample, std::size_t channel = 0) {
    if (!active_) return sample;
    const float wet = processWet(sample, channel);
    return isLong_ ? (sample + wet) * 0.5f : wet;
  }

  float processWet(float sample, std::size_t channel = 0) {
    if (!active_) return sample;
    const float wet = players_[channel].process(sample, isLong_) * normalization_;
    return isLong_ ? wet : wet * cabinetPad;
  }

  [[nodiscard]] int tailSamples() const noexcept {
    return kernels_[0].empty() ? 0 : static_cast<int>(kernels_[0].size() - 1);
  }

private:
  static constexpr double chainRate = 48000.0;
  static constexpr std::size_t maximumSeconds = 10;
  static constexpr std::size_t partition = 128;
  static constexpr float cabinetPad = 0.12589254f;  // -18 dB

  static std::vector<float> resample(std::span<const float> samples, double ratio) {
    if (ratio == 1.0) return {samples.begin(), samples.end()};
    const auto outputFrames = static_cast<std::size_t>(
        std::nearbyint(std::max(1.0, samples.size() / ratio)));

    // Match the measured cabinet response with linear interpolation and a
    // second-order Butterworth low-pass on the higher-rate side.
    const double cutoff = std::max(0.001, 0.5 * std::min(ratio, 1.0 / ratio));
    const double angle = 2.0 * std::numbers::pi * cutoff;
    const double cosAngle = std::cos(angle);
    const double alpha = std::sin(angle) / std::numbers::sqrt2;
    const double scale = 1.0 / (1.0 + alpha);
    const double b0 = (1.0 - cosAngle) * 0.5 * scale;
    pulp::signal::Biquad64 lowPass;
    lowPass.set_coefficients(pulp::signal::Biquad64::Coefficients{
        b0, 2.0 * b0, b0, -2.0 * cosAngle * scale, (1.0 - alpha) * scale});

    std::vector<float> source(samples.begin(), samples.end());
    source.push_back(0.0f);
    if (ratio > 1.0001)
      for (auto& sample : source) sample = static_cast<float>(lowPass.process(sample));

    std::vector<float> kernel(outputFrames);
    for (std::size_t frame = 0; frame < outputFrames; ++frame) {
      const double position = frame * ratio;
      const auto index = static_cast<std::size_t>(position);
      const float fraction = static_cast<float>(position - index);
      float sample = std::lerp(source[index], source[index + 1], fraction);
      if (ratio < 0.9999) sample = static_cast<float>(lowPass.process(sample));
      kernel[frame] = sample * static_cast<float>(ratio);
    }
    return kernel;
  }

  struct KernelPlayer {
    void prepare(std::span<const float> kernel, bool longIr) {
      const auto direct = std::min(kernel.size(), partition);
      head.set_coefficients({kernel.begin(), kernel.begin() + direct});
      const auto split = longIr ? std::min(kernel.size(), LongTail::firstTap) : kernel.size();
      hasTail = split > direct;
      if (hasTail) tail.load_ir(kernel.data() + direct, split - direct, partition);
      if (split < kernel.size()) longTail.prepare(kernel.subspan(split));
      pendingOutput.fill(0.0f);
      position = 0;
    }

    float process(float sample, bool longIr) {
      float convolved = head.process(sample);
      if (hasTail) {
        convolved += pendingOutput[position];
        pendingInput[position] = sample;
        if (++position == partition) {
          tail.process(pendingInput.data(), pendingOutput.data(), partition);
          if (longIr) {
            std::array<float, partition> late;
            longTail.process(pendingInput, late);
            for (std::size_t i = 0; i < partition; ++i) pendingOutput[i] += late[i];
          }
          position = 0;
        }
      }
      return convolved;
    }

    using LongTail = DistributedIrTail<partition>;
    static_assert(LongTail::firstTap < chainRate);
    pulp::signal::FirFilter head;
    pulp::signal::PartitionedConvolver tail;
    LongTail longTail;
    std::array<float, partition> pendingInput{}, pendingOutput{};
    std::size_t position = 0;
    bool hasTail = false;
  };

  std::array<std::vector<float>, 2> kernels_;
  std::array<KernelPlayer, 2> players_;
  float normalization_ = 1.0f;
  bool stereo_ = false;
  bool stereoPlayback_ = false;
  bool isLong_ = false;
  bool active_ = false;
};

}  // namespace t3k
