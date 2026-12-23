#pragma once

#include <pulp/runtime/spsc_queue.hpp>
#include <pulp/signal/yin_tracker.hpp>

#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>

namespace t3k {

// The audio callback only folds, decimates, and enqueues. The editor owns YIN.
class TunerInput {
public:
  struct Packet {
    std::array<float, 32> samples{};
    double rate = 0;
    uint32_t epoch = 0;
  };

  bool open() noexcept {
    uint32_t state = state_.load(std::memory_order_relaxed);
    if ((state & 1u) != 0) return false;
    return state_.compare_exchange_strong(state, state + 1, std::memory_order_acq_rel);
  }

  void close() noexcept {
    muted_.store(false, std::memory_order_relaxed);
    state_.fetch_add(1, std::memory_order_release);
  }

  void setMuted(bool muted) noexcept { muted_.store(muted, std::memory_order_relaxed); }
  bool muted() const noexcept {
    return (state_.load(std::memory_order_acquire) & 1u) != 0 &&
           muted_.load(std::memory_order_relaxed);
  }

  void prepare(double rate) noexcept {
    decimation_ = std::max(1, static_cast<int>(std::lround(rate / 8000)));
    packet_.rate = rate / decimation_;
    resetPacket(0);
  }

  void capture(const float* left, const float* right, std::size_t count) noexcept {
    const uint32_t epoch = state_.load(std::memory_order_acquire);
    if ((epoch & 1u) == 0) return;
    if (packet_.epoch != epoch) resetPacket(epoch);
    for (std::size_t i = 0; i < count; ++i) {
      const float input = left ? left[i] : 0;
      sum_ += right ? .5f * input + .5f * right[i] : input;
      if (++collected_ < decimation_) continue;
      packet_.samples[written_++] = sum_ / decimation_;
      sum_ = 0;
      collected_ = 0;
      if (written_ == packet_.samples.size()) {
        if (!queue_.try_push(packet_)) discontinuity_.store(true, std::memory_order_release);
        written_ = 0;
      }
    }
  }

  struct Reading {
    double frequency = 0;
    int cents = 0;
    int note = 0;
    bool operator==(const Reading&) const = default;
  };

  Reading read() {
    const auto epoch = state_.load(std::memory_order_acquire);
    if (readerEpoch_ != epoch || discontinuity_.exchange(false, std::memory_order_acq_rel)) {
      tracker_.discard_history();
      readerEpoch_ = epoch;
      reading_ = {};
    }

    const auto now = std::chrono::steady_clock::now();
    Packet packet;
    while (queue_.try_pop(packet)) {
      if (packet.epoch != epoch) continue;
      lastPacket_ = now;
      if (readerRate_ != packet.rate) {
        tracker_.set_f0_range(50, 1500);
        tracker_.prepare(packet.rate);
        readerRate_ = packet.rate;
        reading_ = {};
      }
      for (float sample : packet.samples) {
        if (!tracker_.process(sample)) continue;
        const double hz = tracker_.voiced() ? tracker_.f0_hz() : 0;
        if (hz <= 0 || !std::isfinite(hz)) {
          reading_ = {};
          continue;
        }
        const auto semitones = 69 + 12 * std::log2(hz / 440);
        const auto nearest = static_cast<int>(std::lround(semitones));
        reading_ = {std::round(hz * 10) / 10,
                    static_cast<int>(std::lround(100 * (semitones - nearest))),
                    (nearest % 12 + 12) % 12};
      }
    }
    if (now - lastPacket_ > std::chrono::milliseconds(250)) reading_ = {};
    return reading_;
  }

private:
  void resetPacket(uint32_t epoch) noexcept {
    packet_.epoch = epoch;
    sum_ = 0;
    collected_ = 0;
    written_ = 0;
  }

  std::atomic<uint32_t> state_{0};
  std::atomic<bool> muted_{false};
  std::atomic<bool> discontinuity_{false};
  pulp::runtime::SpscQueue<Packet, 64> queue_;

  Packet packet_;
  int decimation_ = 6;
  float sum_ = 0;
  int collected_ = 0;
  std::size_t written_ = 0;

  pulp::signal::YinTrackerT<float> tracker_;
  uint32_t readerEpoch_ = 0;
  double readerRate_ = 0;
  Reading reading_;
  std::chrono::steady_clock::time_point lastPacket_{};
};

}  // namespace t3k
