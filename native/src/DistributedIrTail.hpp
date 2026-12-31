#pragma once

#include <pulp/signal/fft.hpp>
#include <pulp/signal/simd_buffer.hpp>

#include <algorithm>
#include <array>
#include <complex>
#include <cstddef>
#include <span>
#include <stdexcept>
#include <vector>

namespace t3k {

// Overlap-save for the late part of a cabinet impulse. An entire response
// worth of spectral products in one callback can exceed its audio budget.
// Split that work into K adjacent ranges and do one range per small block.
// Each channel owns its history. No thread, lock or allocation in process().
template <std::size_t Block>
class DistributedIrTail {
  static constexpr std::size_t k = 16;
  static constexpr std::size_t group = k * Block;
  static constexpr std::size_t bins = group + 1;
  using Complex = std::complex<float>;
  using Samples = std::array<float, Block>;

public:
  // First collect K blocks, then spend K blocks on their convolution.
  // CabinetStage renders the result of a small block on the next block.
  static constexpr std::size_t firstTap = 2 * group;

  void prepare(std::span<const float> taps) {
    if (taps.empty()) throw std::invalid_argument("Empty long IR tail");
    fft_ = pulp::signal::Fft(2 * group);
    if (!fft_.ready()) throw std::runtime_error("Could not prepare long IR transform");
    partitions_ = (taps.size() + group - 1) / group;
    impulse_.resize(partitions_ * bins);
    history_.assign(partitions_ * bins, Complex{});
    sum_.resize(bins);
    inverse_.resize(bins);
    window_.resize(2 * group);
    output_.resize(2 * group);
    for (std::size_t p = 0; p < partitions_; ++p) {
      window_.clear();
      const auto chunk = taps.first(std::min(group, taps.size()));
      std::copy(chunk.begin(), chunk.end(), window_.data());
      fft_.forward_real_half(window_.data(), impulse_.data() + p * bins);
      taps = taps.subspan(chunk.size());
    }
    window_.clear();
    output_.clear();
    newest_ = partitions_ - 1;
    offset_ = 0;
    started_ = false;
  }

  void process(const Samples& input, Samples& output) noexcept {
    std::copy(input.begin(), input.end(), window_.data() + group + offset_);
    offset_ = (offset_ + Block) % group;
    // Emit slice zero as the next input group fills. Emit the final slice
    // just before the inverse transform replaces this output buffer.
    std::copy_n(output_.data() + group + offset_, Block, output.data());
    if (offset_ == 0) {
      newest_ = (newest_ + 1) % partitions_;
      fft_.forward_real_half(window_.data(), history_.data() + newest_ * bins);
      std::copy_n(window_.data() + group, group, window_.data());
      std::fill(sum_.begin(), sum_.end(), Wide{});
      started_ = true;
    }
    if (!started_) return;
    const auto phase = offset_ / Block;
    accumulate(phase * partitions_ / k, (phase + 1) * partitions_ / k);
    if (phase == k - 1) {
      for (std::size_t i = 0; i < bins; ++i) inverse_[i] = static_cast<Complex>(sum_[i]);
      fft_.inverse_real_half(inverse_.data(), output_.data());
    }
  }

private:
  // Same finite-input arithmetic as Pulp's PartitionedConvolver. Grouping
  // products saves accumulator traffic and keeps the inner loop vectorizable.
  // Keep the FFT and stored spectra in float. Widen each product before
  // summation so quiet reflections survive cancellation across partitions.
  using Wide = std::complex<double>;
  static Wide product(Complex a, Complex b) noexcept {
    return {a.real() * b.real() - a.imag() * b.imag(),
            a.real() * b.imag() + a.imag() * b.real()};
  }

  void accumulate(std::size_t p, std::size_t end) noexcept {
    const auto input = [&](std::size_t age) {
      return history_.data() + ((newest_ + partitions_ - age) % partitions_) * bins;
    };
    for (; p + 4 <= end; p += 4) {
      const auto* a = input(p);
      const auto* b = input(p + 1);
      const auto* c = input(p + 2);
      const auto* d = input(p + 3);
      const auto* ir = impulse_.data() + p * bins;
      for (std::size_t i = 0; i < bins; ++i) {
        sum_[i] += (product(a[i], ir[i]) + product(b[i], ir[bins + i])) +
                   (product(c[i], ir[2 * bins + i]) + product(d[i], ir[3 * bins + i]));
      }
    }
    for (; p < end; ++p) {
      const auto* a = input(p);
      const auto* ir = impulse_.data() + p * bins;
      for (std::size_t i = 0; i < bins; ++i) sum_[i] += product(a[i], ir[i]);
    }
  }

  pulp::signal::Fft fft_;
  pulp::signal::AlignedBuffer window_, output_;
  std::vector<Complex> impulse_, history_, inverse_;
  std::vector<Wide> sum_;
  std::size_t partitions_{}, newest_{}, offset_{};
  bool started_{};
};

}  // namespace t3k
