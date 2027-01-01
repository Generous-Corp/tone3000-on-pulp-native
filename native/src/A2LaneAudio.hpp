#pragma once

#include "StandaloneLanes.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <new>
#include <span>
#include <vector>

namespace t3k {

// A bounded, in-memory lane recorder for explicit standalone qualification.
// The fixture is already decoded and converted to the host rate. The caller
// owns its bytes, hash verification and sample-rate conversion. This class
// never opens a file, consults a clock, or creates a microphone input.
class A2LaneAudioRecorder final {
public:
  static constexpr std::size_t laneCount = StandaloneLanes::count;
  static constexpr std::size_t maximumCallbacks = 588;
  static constexpr std::size_t maximumBlockFrames = 128;

  using Input = pulp::audio::BufferView<const float>;
  using Inputs = StandaloneLanes::Inputs;
  using Outputs = StandaloneLanes::Inputs;

  struct Fixture {
    std::span<const float> left;
    std::span<const float> right;
  };

  struct PrepareOptions {
    std::uint32_t sampleRate = 0;
    std::uint32_t blockFrames = 0;
    std::uint32_t lanes = 0;
  };

  struct Status {
    bool prepared = false;
    bool writing = false;
    bool stopped = false;
    bool valid = false;
    bool complete = false;
    bool partial = false;
    bool overflow = false;
    bool orderingError = false;
    bool invalidInput = false;
    bool invalidOutput = false;
    bool nonFinite = false;
    std::uint32_t sampleRate = 0;
    std::size_t blockFrames = 0;
    std::size_t lanes = 0;
    std::size_t callbacks = 0;
    std::size_t frames = 0;
    std::size_t capacityCallbacks = 0;
    std::size_t capacityFrames = 0;
    std::size_t invalidCallbacks = 0;
    std::size_t overflowCallbacks = 0;
    std::size_t overflowFrames = 0;
  };

  A2LaneAudioRecorder() = default;
  A2LaneAudioRecorder(const A2LaneAudioRecorder&) = delete;
  A2LaneAudioRecorder& operator=(const A2LaneAudioRecorder&) = delete;

  // Control thread only. A fixture must contain at least the complete target
  // interval plus the largest path offset. Both spans are paired sample for
  // sample and must remain finite. No source data is repeated or synthesized.
  [[nodiscard]] bool prepare(const Fixture& fixture, const PrepareOptions& options) {
    clear();

    const auto targetCallbacks = callbackCapacity(options.sampleRate);
    if (!targetCallbacks || !validBlock(options.blockFrames) ||
        (options.lanes != 1 && options.lanes != laneCount) || fixture.left.size() != fixture.right.size())
      return false;

    const auto totalFrames = targetCallbacks * static_cast<std::size_t>(options.blockFrames);
    const auto requiredFixtureFrames = totalFrames + paths[options.lanes - 1].offset;
    if (fixture.left.size() < requiredFixtureFrames) return false;

    bool sourceHasSignal = false;
    for (std::size_t frame = 0; frame < fixture.left.size(); ++frame) {
      const auto left = fixture.left[frame];
      const auto right = fixture.right[frame];
      if (!std::isfinite(left) || !std::isfinite(right)) return false;
      sourceHasSignal = sourceHasSignal || left != 0.0f || right != 0.0f;
    }
    if (!sourceHasSignal) return false;

    // Each configured lane must have signal-bearing source material. This
    // prevents a valid source with an accidentally silent selected path from
    // becoming qualification evidence.
    for (std::size_t lane = 0; lane < options.lanes; ++lane) {
      bool pathHasSignal = false;
      const auto path = paths[lane];
      for (std::size_t frame = 0; frame < totalFrames; ++frame) {
        const auto sourceFrame = frame + path.offset;
        const auto left = fixture.left[sourceFrame] * path.gain;
        const auto right = fixture.right[sourceFrame] * path.gain;
        if (!std::isfinite(left) || !std::isfinite(right)) return false;
        pathHasSignal = pathHasSignal || left != 0.0f || right != 0.0f;
      }
      if (!pathHasSignal) return false;
    }

    const auto samples = options.lanes * 2 * totalFrames;
    try {
      // assign() zero-initializes every element. These three bounded buffers
      // are deliberately touched before any callback can use them.
      generatedInput_.assign(samples, 0.0f);
      capturedInput_.assign(samples, 0.0f);
      capturedOutput_.assign(samples, 0.0f);
    } catch (const std::bad_alloc&) {
      clear();
      return false;
    }

    for (std::size_t lane = 0; lane < options.lanes; ++lane) {
      const auto path = paths[lane];
      for (std::size_t frame = 0; frame < totalFrames; ++frame) {
        const auto sourceFrame = frame + path.offset;
        generatedInput_[storageOffset(lane, 0, frame, totalFrames)] =
            fixture.left[sourceFrame] * path.gain;
        generatedInput_[storageOffset(lane, 1, frame, totalFrames)] =
            fixture.right[sourceFrame] * path.gain;
      }
    }

    sampleRate_ = options.sampleRate;
    blockFrames_ = options.blockFrames;
    laneCount_ = options.lanes;
    capacityCallbacks_ = targetCallbacks;
    capacityFrames_ = totalFrames;
    bindCapturedPointers();
    state_ = State::ready;
    return true;
  }

  // Convenience form for callers that already have the three validated
  // scalar settings at the call site.
  [[nodiscard]] bool prepare(const Fixture& fixture, std::uint32_t sampleRate,
                             std::uint32_t blockFrames, std::uint32_t lanes) {
    return prepare(fixture, PrepareOptions{sampleRate, blockFrames, lanes});
  }

  // Control thread only. This releases the logical capture and makes all
  // previously captured samples inaccessible. It may retain vector capacity
  // for reuse on a later control-side prepare.
  void clear() noexcept {
    state_ = State::empty;
    sampleRate_ = blockFrames_ = laneCount_ = 0;
    capacityCallbacks_ = capacityFrames_ = 0;
    writtenCallbacks_ = 0;
    invalidCallbacks_ = overflowCallbacks_ = overflowFrames_ = 0;
    overflow_ = orderingError_ = invalidInput_ = invalidOutput_ = nonFinite_ = false;
    generatedInput_.clear();
    capturedInput_.clear();
    capturedOutput_.clear();
    inputPointers_ = {};
    capturedInputPointers_ = {};
    capturedOutputPointers_ = {};
  }

  [[nodiscard]] bool prepared() const noexcept { return state_ != State::empty; }

  // The returned views reference independent, pre-generated lane storage.
  // Each callback has its own stable pointer set, so a later inputViews() call
  // does not retarget an earlier view. Views remain valid until clear() or
  // prepare(). This method is usable before startWriting() for uncaptured
  // warmup.
  [[nodiscard]] bool inputViews(std::size_t callback, Inputs& result) const noexcept {
    result = {};
    if (state_ == State::empty || callback >= capacityCallbacks_) return false;

    for (std::size_t lane = 0; lane < laneCount_; ++lane) {
      result[lane] = Input(inputPointers_[callback][lane].data(), 2, blockFrames_);
    }
    return true;
  }

  [[nodiscard]] Inputs inputViews(std::size_t callback) const noexcept {
    Inputs result{};
    if (!inputViews(callback, result)) return {};
    return result;
  }

  // Control thread only. The host must stop callbacks before starting or
  // restarting a writer. Resetting here prevents any old partial window from
  // being exposed through a later capture.
  [[nodiscard]] bool startWriting() noexcept {
    if (state_ != State::ready && state_ != State::stopped) return false;
    std::fill(capturedInput_.begin(), capturedInput_.end(), 0.0f);
    std::fill(capturedOutput_.begin(), capturedOutput_.end(), 0.0f);
    writtenCallbacks_ = 0;
    invalidCallbacks_ = overflowCallbacks_ = overflowFrames_ = 0;
    overflow_ = orderingError_ = invalidInput_ = invalidOutput_ = nonFinite_ = false;
    state_ = State::writing;
    return true;
  }

  // One callback writer only. The caller supplies the exact input views that
  // reached StandaloneLanes and the real output views returned by each lane.
  // BufferView carries no ownership or provenance, so the recorder cannot
  // independently prove that an output view came from that lane.
  // This function never waits, allocates, locks, performs IO, or invents a
  // replacement sample. A shape or finite-value failure consumes the callback
  // slot and marks it invalid. An out-of-order callback stops the writer.
  [[nodiscard]] bool write(std::size_t callback, const Inputs& actualInputs,
                           const Outputs& actualOutputs) noexcept {
    if (state_ != State::writing) return false;
    if (callback >= capacityCallbacks_) {
      overflow_ = true;
      saturatingIncrement(overflowCallbacks_);
      saturatingAdd(overflowFrames_, blockFrames_);
      if (callback != writtenCallbacks_) orderingError_ = true;
      state_ = State::failed;
      return false;
    }
    if (callback != writtenCallbacks_) {
      orderingError_ = true;
      state_ = State::failed;
      return false;
    }

    bool callbackValid = true;
    const auto frame = callback * blockFrames_;
    for (std::size_t lane = 0; lane < laneCount_; ++lane) {
      clearCapturedBlock(lane, frame);

      const auto& input = actualInputs[lane];
      const auto& output = actualOutputs[lane];
      // Only the exact, immutable view for this lane and block is valid.
      // Wrong-slot data can still be finite and have the right shape.
      const bool inputShape = validView(input) &&
          input.channel_ptr(0) == inputPointers_[callback][lane][0] &&
          input.channel_ptr(1) == inputPointers_[callback][lane][1];
      const bool outputShape = isolatedOutput(actualOutputs, lane);
      const bool inputFinite = inputShape && finiteView(input);
      const bool outputFinite = outputShape && finiteView(output);

      if (!inputShape) invalidInput_ = true;
      if (!outputShape) invalidOutput_ = true;
      if (inputShape && !inputFinite) {
        invalidInput_ = true;
        nonFinite_ = true;
      }
      if (outputShape && !outputFinite) {
        invalidOutput_ = true;
        nonFinite_ = true;
      }

      if (inputFinite) copyInto(capturedInput_, lane, frame, input);
      if (outputFinite) copyInto(capturedOutput_, lane, frame, output);
      callbackValid = callbackValid && inputFinite && outputFinite;
    }

    ++writtenCallbacks_;
    if (!callbackValid) ++invalidCallbacks_;
    return callbackValid;
  }

  // Control thread only. The host owns the callback quiescence boundary.
  // Nothing here waits for an audio callback.
  void stopWriting() noexcept {
    if (state_ == State::writing || state_ == State::failed || state_ == State::ready)
      state_ = State::stopped;
  }

  [[nodiscard]] Status status() const noexcept {
    Status result;
    result.prepared = state_ != State::empty;
    result.writing = state_ == State::writing;
    result.stopped = state_ == State::stopped;
    result.sampleRate = sampleRate_;
    result.blockFrames = blockFrames_;
    result.lanes = laneCount_;
    result.callbacks = writtenCallbacks_;
    result.frames = writtenCallbacks_ * blockFrames_;
    result.capacityCallbacks = capacityCallbacks_;
    result.capacityFrames = capacityFrames_;
    result.invalidCallbacks = invalidCallbacks_;
    result.overflowCallbacks = overflowCallbacks_;
    result.overflowFrames = overflowFrames_;
    result.overflow = overflow_;
    result.orderingError = orderingError_;
    result.invalidInput = invalidInput_;
    result.invalidOutput = invalidOutput_;
    result.nonFinite = nonFinite_;
    result.complete = result.stopped && writtenCallbacks_ == capacityCallbacks_;
    result.partial = result.stopped && writtenCallbacks_ < capacityCallbacks_;
    result.valid = result.stopped && result.prepared && writtenCallbacks_ > 0 && !overflow_ &&
                   !orderingError_ &&
                   !invalidInput_ && !invalidOutput_ && !nonFinite_ && invalidCallbacks_ == 0;
    return result;
  }

  // Borrowed views expire at startWriting(), prepare(), clear() or destruction.
  // Control-side access only after stopWriting(). A partial view contains
  // exactly the written callback prefix. If status().valid is false, these
  // samples are diagnostic storage and must not be treated as qualification.
  [[nodiscard]] Input capturedInput(std::size_t lane) const noexcept {
    if (state_ != State::stopped || lane >= laneCount_ || !writtenCallbacks_) return {};
    return Input(capturedInputPointers_[lane].data(), 2, writtenCallbacks_ * blockFrames_);
  }

  [[nodiscard]] Input capturedOutput(std::size_t lane) const noexcept {
    if (state_ != State::stopped || lane >= laneCount_ || !writtenCallbacks_) return {};
    return Input(capturedOutputPointers_[lane].data(), 2, writtenCallbacks_ * blockFrames_);
  }

  // The deterministic source path of a lane: frame n of lane L is
  // fixture[n + pathOffset(L)] * pathGain(L). Evidence records both so a
  // reviewer can rebuild every lane's input from the fixture.
  static constexpr std::size_t pathOffset(std::size_t lane) noexcept { return lane < laneCount ? paths[lane].offset : 0; }
  static constexpr float pathGain(std::size_t lane) noexcept { return lane < laneCount ? paths[lane].gain : 0.0f; }

private:
  struct Path {
    std::size_t offset;
    float gain;
  };

  // Lane identity is deterministic and remains separate in storage.
  // lane 0 uses fixture[n] at unity, lane 1 uses fixture[n+1] at -0.75,
  // lane 2 uses fixture[n+2] at +0.5, and lane 3 uses fixture[n+3] at -0.25.
  inline static constexpr std::array<Path, laneCount> paths{{
      {0, 1.0f},
      {1, -0.75f},
      {2, 0.5f},
      {3, -0.25f},
  }};

  enum class State : std::uint8_t { empty, ready, writing, stopped, failed };

  static constexpr std::size_t callbackCapacity(std::uint32_t rate) noexcept {
    return rate == 44100 ? 588 : (rate == 48000 || rate == 96000 ? 512 : 0);
  }

  static constexpr bool validBlock(std::uint32_t frames) noexcept {
    return frames == 32 || frames == 64 || frames == 128;
  }

  static std::size_t storageOffset(std::size_t lane, std::size_t channel, std::size_t frame,
                                   std::size_t totalFrames) noexcept {
    return (lane * 2 + channel) * totalFrames + frame;
  }

  bool validView(const Input& view) const noexcept {
    return view.num_channels() == 2 && view.num_samples() == blockFrames_ &&
           view.has_valid_channels();
  }

  // Pointers must refer to live channel buffers supplied by the host.
  // Compare byte distances instead of adding potentially wrapping addresses.
  static bool overlaps(const float* a, std::size_t countA,
                       const float* b, std::size_t countB) noexcept {
    const auto x = reinterpret_cast<std::uintptr_t>(a);
    const auto y = reinterpret_cast<std::uintptr_t>(b);
    return x <= y ? y - x < countA * sizeof(float) : x - y < countB * sizeof(float);
  }

  bool isolatedOutput(const Outputs& outputs, std::size_t lane) const noexcept {
    if (!validView(outputs[lane])) return false;
    for (std::size_t channel = 0; channel < 2; ++channel) {
      const auto* data = outputs[lane].channel_ptr(channel);
      for (const auto* storage : {&generatedInput_, &capturedInput_, &capturedOutput_})
        if (overlaps(data, blockFrames_, storage->data(), storage->size())) return false;
      for (std::size_t other = 0; other <= lane; ++other) {
        if (!validView(outputs[other])) return false;
        const auto count = other == lane ? channel : 2;
        for (std::size_t i = 0; i < count; ++i)
          if (overlaps(data, blockFrames_, outputs[other].channel_ptr(i), blockFrames_))
            return false;
      }
    }
    return true;
  }

  static bool finiteView(const Input& view) noexcept {
    for (std::size_t channel = 0; channel < 2; ++channel)
      for (std::size_t frame = 0; frame < view.num_samples(); ++frame)
        if (!std::isfinite(view.channel_ptr(channel)[frame])) return false;
    return true;
  }

  void copyInto(std::vector<float>& destination, std::size_t lane, std::size_t frame,
                const Input& source) noexcept {
    for (std::size_t channel = 0; channel < 2; ++channel)
      std::copy_n(source.channel_ptr(channel), blockFrames_,
                  destination.data() + storageOffset(lane, channel, frame, capacityFrames_));
  }

  void clearCapturedBlock(std::size_t lane, std::size_t frame) noexcept {
    for (std::size_t channel = 0; channel < 2; ++channel)
      std::fill_n(capturedInput_.data() + storageOffset(lane, channel, frame, capacityFrames_),
                  blockFrames_, 0.0f);
    for (std::size_t channel = 0; channel < 2; ++channel)
      std::fill_n(capturedOutput_.data() + storageOffset(lane, channel, frame, capacityFrames_),
                  blockFrames_, 0.0f);
  }

  void bindCapturedPointers() noexcept {
    inputPointers_ = {};
    capturedInputPointers_ = {};
    capturedOutputPointers_ = {};
    if (generatedInput_.empty()) return;
    for (std::size_t callback = 0; callback < capacityCallbacks_; ++callback) {
      const auto frame = callback * blockFrames_;
      for (std::size_t lane = 0; lane < laneCount_; ++lane) {
        for (std::size_t channel = 0; channel < 2; ++channel)
          inputPointers_[callback][lane][channel] = generatedInput_.data() +
                                                   storageOffset(lane, channel, frame,
                                                                 capacityFrames_);
      }
    }
    for (std::size_t lane = 0; lane < laneCount_; ++lane) {
      for (std::size_t channel = 0; channel < 2; ++channel) {
        capturedInputPointers_[lane][channel] = capturedInput_.data() +
                                                storageOffset(lane, channel, 0, capacityFrames_);
        capturedOutputPointers_[lane][channel] = capturedOutput_.data() +
                                                 storageOffset(lane, channel, 0, capacityFrames_);
      }
    }
  }

  static void saturatingIncrement(std::size_t& value) noexcept {
    if (value != std::numeric_limits<std::size_t>::max()) ++value;
  }

  static void saturatingAdd(std::size_t& value, std::size_t amount) noexcept {
    const auto maximum = std::numeric_limits<std::size_t>::max();
    if (value > maximum - amount) value = maximum;
    else value += amount;
  }

  State state_ = State::empty;
  std::uint32_t sampleRate_ = 0;
  std::size_t blockFrames_ = 0;
  std::size_t laneCount_ = 0;
  std::size_t capacityCallbacks_ = 0;
  std::size_t capacityFrames_ = 0;
  std::size_t writtenCallbacks_ = 0;
  std::size_t invalidCallbacks_ = 0;
  std::size_t overflowCallbacks_ = 0;
  std::size_t overflowFrames_ = 0;
  bool overflow_ = false;
  bool orderingError_ = false;
  bool invalidInput_ = false;
  bool invalidOutput_ = false;
  bool nonFinite_ = false;
  std::vector<float> generatedInput_;
  std::vector<float> capturedInput_;
  std::vector<float> capturedOutput_;
  using InputPointerSet = std::array<std::array<const float*, 2>, laneCount>;
  std::array<InputPointerSet, maximumCallbacks> inputPointers_{};
  std::array<std::array<const float*, 2>, laneCount> capturedInputPointers_{};
  std::array<std::array<const float*, 2>, laneCount> capturedOutputPointers_{};
};

} // namespace t3k
