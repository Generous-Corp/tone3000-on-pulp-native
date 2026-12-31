#pragma once

#include <pulp/format/processor.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <utility>

namespace t3k {

// The host owns four already prepared processors and their independent
// state stores. Dispatch one device callback to parallel signal paths in
// the same process. The lane outputs stay separate for capture before mix.
class StandaloneLanes final {
public:
  static constexpr std::size_t count = 4;
  using Processors = std::array<pulp::format::Processor*, count>;
  using Input = pulp::audio::BufferView<const float>;
  using Inputs = std::array<Input, count>;

  StandaloneLanes() = default;
  StandaloneLanes(const StandaloneLanes&) = delete;
  StandaloneLanes& operator=(const StandaloneLanes&) = delete;

  // Control thread only. Stop rendering before preparing or releasing
  // any lane. TONE3000 is an audio effect, so no MIDI events are supplied.
  [[nodiscard]] bool prepare(Processors processors, const pulp::format::PrepareContext& context) {
    clear();
    if (!std::isfinite(context.sample_rate) || context.sample_rate <= 0 ||
        context.max_buffer_size <= 0 || context.input_channels != 2 || context.output_channels != 2)
      return false;
    for (std::size_t i = 0; i < count; ++i) {
      if (!processors[i]) return false;
      for (std::size_t j = 0; j < i; ++j)
        if (processors[j] == processors[i]) return false;
    }
    for (auto& lane : lanes_) {
      lane.input.resize(2, context.max_buffer_size);
      lane.output.resize(2, context.max_buffer_size);
      lane.midiIn.set_realtime_capacity_limit();
      lane.midiOut.set_realtime_capacity_limit();
    }
    processors_ = processors;
    sampleRate_ = context.sample_rate;
    capacity_ = context.max_buffer_size;
    return true;
  }

  void clear() noexcept {
    processors_ = {};
    capacity_ = lastFrames_ = 0;
  }

  [[nodiscard]] bool process(const Inputs& inputs, const pulp::format::ProcessContext& context) noexcept {
    lastFrames_ = 0;
    if (context.sample_rate != sampleRate_ || context.num_samples <= 0 ||
        static_cast<std::size_t>(context.num_samples) > capacity_) return false;
    const auto frames = static_cast<std::size_t>(context.num_samples);
    for (const auto& input : inputs)
      if (input.num_channels() != 2 || input.num_samples() != frames || !input.has_valid_channels())
        return false;
    // Snapshot all the inputs before writing any output. A caller can
    // pass a shared source or even the previous block's lane outputs.
    for (std::size_t i = 0; i < count; ++i)
      for (std::size_t channel = 0; channel < 2; ++channel)
        std::copy_n(inputs[i].channel_ptr(channel), frames, lanes_[i].input.channel(channel).data());
    for (std::size_t i = 0; i < count; ++i) {
      auto& lane = lanes_[i];
      auto out = lane.output.view().slice(0, frames);
      out.clear();
      lane.midiIn.clear();
      lane.midiOut.clear();
      processors_[i]->process(out, std::as_const(lane.input).view().slice(0, frames),
                              lane.midiIn, lane.midiOut, context);
    }
    lastFrames_ = frames;
    return true;
  }

  // Audio thread only, until the next callback. Never expose stale samples
  // after a short block, failure, teardown or change of configuration.
  [[nodiscard]] Input output(std::size_t lane) const noexcept {
    if (lane >= count || !lastFrames_) return {};
    return lanes_[lane].output.view().slice(0, lastFrames_);
  }

private:
  struct Lane {
    pulp::audio::Buffer<float> input, output;
    pulp::midi::MidiBuffer midiIn, midiOut;
  };
  std::array<Lane, count> lanes_;
  Processors processors_{};
  double sampleRate_{};
  std::size_t capacity_{}, lastFrames_{};
};

} // namespace t3k
