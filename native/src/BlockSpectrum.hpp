#pragma once

#include <pulp/runtime/spsc_queue.hpp>
#include <pulp/signal/spectrum_analyzer.hpp>

#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace t3k {

class BlockSpectrum {
public:
  using Bins = std::array<float, 64>;

  bool open(std::size_t index) {
    auto state = selection_.load(std::memory_order_relaxed);
    if ((state & indexMask) != 0) return false;
    const uint32_t next = state | static_cast<uint32_t>(index + 1);
    return selection_.compare_exchange_strong(state, next, std::memory_order_acq_rel);
  }

  void close() noexcept {
    const auto state = selection_.load(std::memory_order_relaxed);
    selection_.store((state & ~indexMask) + indexMask + 1, std::memory_order_release);
  }

  uint32_t selection() const noexcept { return selection_.load(std::memory_order_acquire); }
  static bool selected(uint32_t selection, std::size_t index) noexcept {
    return (selection & indexMask) == index + 1;
  }

  void capture(uint32_t selection, float left, float right) noexcept {
    if (packet_.selection != selection) {
      packet_.selection = selection;
      written_ = 0;
    }
    packet_.left[written_] = left;
    packet_.right[written_++] = right;
    if (written_ == packet_.left.size()) {
      if (!queue_.try_push(packet_)) discontinuity_.store(true, std::memory_order_release);
      written_ = 0;
    }
  }

  Bins read(double seconds) {
    const auto current = selection();
    if (!analysis_) analysis_.emplace();
    auto& analysis = *analysis_;
    if (analysis.selection != current || discontinuity_.exchange(false, std::memory_order_acq_rel)) {
      for (auto& analyzer : analysis.channels)
        analyzer.configure({.fft_size = 2048, .floor_db = -100.0f});
      analysis.selection = current;
    }
    Packet packet;
    while (queue_.try_pop(packet)) {
      if (packet.selection != current) continue;
      analysis.channels[0].push_samples(packet.left.data(), packet.left.size());
      analysis.channels[1].push_samples(packet.right.data(), packet.right.size());
    }
    std::array<Bins, 2> bins;
    for (std::size_t i = 0; i < bins.size(); ++i) {
      auto& channel = analysis.channels[i];
      channel.update(seconds);
      analysis.mapping.map(channel.bins_db(), bins[i], pulp::signal::SpectrumAggregation::peak);
    }
    for (std::size_t i = 0; i < bins[0].size(); ++i)
      bins[0][i] = std::round(std::max(bins[0][i], bins[1][i]) * 4) / 4;
    return bins[0];
  }

private:
  static constexpr uint32_t indexMask = 31;
  struct Packet {
    uint32_t selection = 0;
    std::array<float, 128> left{}, right{};
  };

  struct Analysis {
    Analysis() { mapping.configure({.columns = Bins{}.size(), .floor_db = -100.0f, .ceiling_db = 0.0f}); }
    uint32_t selection = 0;
    std::array<pulp::signal::SpectrumAnalyzer, 2> channels;
    pulp::signal::SpectrumBinMapping mapping;
  };

  std::atomic<uint32_t> selection_{0};
  std::atomic<bool> discontinuity_{false};
  pulp::runtime::SpscQueue<Packet, 64> queue_;
  Packet packet_;
  std::size_t written_ = 0;
  std::optional<Analysis> analysis_;
};

}  // namespace t3k
