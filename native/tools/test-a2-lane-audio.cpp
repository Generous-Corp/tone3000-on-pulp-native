#include "src/A2LaneAudio.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

namespace {

using Recorder = t3k::A2LaneAudioRecorder;
using Inputs = Recorder::Inputs;
using Outputs = Recorder::Outputs;
constexpr std::size_t block = 32;
constexpr std::size_t fixtureFrames = Recorder::maximumCallbacks * block + 3;

void require(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

bool near(float actual, float expected) {
  return std::fabs(actual - expected) < 1.0e-6f;
}

struct FixtureData {
  std::vector<float> left = std::vector<float>(fixtureFrames);
  std::vector<float> right = std::vector<float>(fixtureFrames);

  FixtureData() {
    for (std::size_t frame = 0; frame < fixtureFrames; ++frame) {
      left[frame] = 0.25f + 0.001f * static_cast<float>(frame);
      right[frame] = -0.5f - 0.002f * static_cast<float>(frame);
    }
  }

  Recorder::Fixture view() const { return {left, right}; }
};

struct OutputBlock {
  std::array<std::array<float, block>, Recorder::laneCount> left{};
  std::array<std::array<float, block>, Recorder::laneCount> right{};
  std::array<std::array<const float*, 2>, Recorder::laneCount> pointers{};

  Outputs views() {
    Outputs result{};
    for (std::size_t lane = 0; lane < Recorder::laneCount; ++lane) {
      pointers[lane] = {left[lane].data(), right[lane].data()};
      result[lane] = Recorder::Input(pointers[lane].data(), 2, block);
    }
    return result;
  }

  void fill(float base) {
    for (std::size_t lane = 0; lane < Recorder::laneCount; ++lane)
      for (std::size_t frame = 0; frame < block; ++frame) {
        left[lane][frame] = base + static_cast<float>(lane * 100 + frame);
        right[lane][frame] = -base - static_cast<float>(lane * 100 + frame);
      }
  }
};

void testPreparationAndShape(const FixtureData& fixture) {
  Recorder recorder;
  for (const auto rate : {44100u, 48000u, 96000u}) {
    require(recorder.prepare(fixture.view(), rate, block, 1), "valid host rate was rejected");
    const auto status = recorder.status();
    require(status.capacityCallbacks == (rate == 44100 ? 588 : 512),
            "wrong callback capacity");
    require(status.capacityFrames == status.capacityCallbacks * block, "wrong frame capacity");
  }

  require(recorder.prepare(fixture.view(), 48000, block, 4), "four lanes were rejected");
  Inputs inputs{};
  require(recorder.inputViews(0, inputs), "warmup input views were unavailable");
  const auto firstLaneSample = inputs[0].channel_ptr(0)[0];
  Inputs laterInputs{};
  require(recorder.inputViews(1, laterInputs), "second warmup input views were unavailable");
  require(near(inputs[0].channel_ptr(0)[0], firstLaneSample),
          "earlier warmup view was retargeted");
  for (std::size_t lane = 0; lane < Recorder::laneCount; ++lane) {
    require(inputs[lane].num_channels() == 2 && inputs[lane].num_samples() == block,
            "input view shape changed");
    require(inputs[lane].has_valid_channels(), "input view storage was invalid");
  }
  require(inputs[0].channel_ptr(0) != inputs[1].channel_ptr(0), "lane inputs were aliased");
  require(near(inputs[0].channel_ptr(0)[0], fixture.left[0]), "lane zero offset changed");
  require(near(inputs[1].channel_ptr(0)[0], -0.75f * fixture.left[1]),
          "lane one polarity or offset changed");
  require(near(inputs[2].channel_ptr(1)[0], 0.5f * fixture.right[2]),
          "lane two gain or offset changed");
  require(near(inputs[3].channel_ptr(1)[0], -0.25f * fixture.right[3]),
          "lane three gain or offset changed");
}

void testAllShapes() {
  Recorder recorder;
  for (unsigned rate : {44100u, 48000u, 96000u}) {
    const auto callbacks = rate == 44100 ? 588u : 512u;
    for (unsigned frames : {32u, 64u, 128u}) {
      for (unsigned count : {1u, 4u}) {
        const std::size_t total = std::size_t{callbacks} * frames;
        std::vector<float> source(total + count - 1, .125f);
        require(recorder.prepare({source, source}, rate, frames, count),
                "exact-size fixture failed");
        require(recorder.status().capacityCallbacks == callbacks, "unexpected window");
        const auto last = recorder.inputViews(callbacks - 1);
        require(last[count - 1].num_samples() == frames, "lost last lane");
        require(!recorder.inputViews(callbacks)[0].num_samples(), "read past last callback");
        require(recorder.startWriting(), "could not start complete capture");
        std::array<std::array<float, 128>, 8> backing{};
        std::array<std::array<const float*, 2>, 4> pointers{};
        Outputs outputs{};
        for (unsigned i = 0; i < count; ++i) {
          pointers[i] = {backing[2 * i].data(), backing[2 * i + 1].data()};
          outputs[i] = Recorder::Input(pointers[i].data(), 2, frames);
        }
        for (unsigned k = 0; k < callbacks; ++k) {
          for (unsigned lane = 0; lane < count; ++lane)
            backing[2 * lane][frames - 1] = static_cast<float>(k + lane);
          require(recorder.write(k, recorder.inputViews(k), outputs), "valid callback lost");
        }
        recorder.stopWriting();
        const auto status = recorder.status();
        require(status.valid && status.complete && status.frames == total,
                "shape did not complete");
        require(recorder.capturedOutput(count - 1).channel_ptr(0)[status.frames - 1] ==
                    static_cast<float>(callbacks + count - 2), "last output sample lost");
        source.pop_back();
        require(!recorder.prepare({source, source}, rate, frames, count),
                "shortened fixture accepted");
      }
    }
  }
}

void testAliasingAndOverflow(const FixtureData& fixture) {
  Recorder recorder;
  require(recorder.prepare(fixture.view(), 48000, block, 4), "alias prepare failed");
  OutputBlock out;
  out.fill(1.0f);
  const auto first = recorder.inputViews(0);
  const auto second = recorder.inputViews(1);
  const auto wronglyAccepted = [&](const Outputs& outputs) {
    require(recorder.startWriting(), "alias restart failed");
    const bool accepted = recorder.write(0, first, outputs);
    recorder.stopWriting();
    return accepted || recorder.status().valid || !recorder.status().invalidOutput;
  };
  const bool current = wronglyAccepted(first);
  const bool stale = wronglyAccepted(second);
  auto views = out.views();
  std::array<float, block + 1> joined{};
  out.pointers[0][0] = joined.data();
  out.pointers[1][1] = joined.data() + 1;
  const bool partial = wronglyAccepted(views);
  views = out.views();
  out.pointers[0][1] = out.pointers[0][0];
  const bool same = wronglyAccepted(views);
  require(recorder.startWriting(), "overflow restart failed");
  require(recorder.write(0, first, out.views()), "valid first write failed");
  require(!recorder.write(512, first, out.views()), "accepted overflow");
  const bool resumed = recorder.write(1, second, out.views());
  recorder.stopWriting();
  const auto status = recorder.status();
  std::cout << "Invalid writes accepted: current=" << current << " stale=" << stale
            << " overlap=" << partial << " duplicate=" << same << " resumed=" << resumed << '\n';
  require(!current && !stale && !partial && !same && !resumed && status.overflow &&
          status.orderingError && status.callbacks == 1 && !status.valid,
          "aliased samples or discontinuous callback stream accepted");
}

void testInvalidStorage(const FixtureData& fixture) {
  Recorder recorder;
  require(!recorder.prepare(fixture.view(), 44101, block, 4), "invalid rate was accepted");
  require(!recorder.prepare(fixture.view(), 48000, 31, 4), "invalid block was accepted");
  require(!recorder.prepare(fixture.view(), 48000, block, 2), "invalid lane count was accepted");

  std::vector<float> silence(fixtureFrames, 0.0f);
  require(!recorder.prepare({silence, silence}, 48000, block, 4),
          "constant silence was accepted");

  std::vector<float> shortFixture(16, 0.25f);
  require(!recorder.prepare({shortFixture, shortFixture}, 48000, block, 4),
          "short fixture was accepted");

  FixtureData valid;
  require(recorder.prepare(valid.view(), 48000, block, 4), "valid fixture was lost");
  require(recorder.startWriting(), "writer did not start");
  Inputs inputs{};
  require(recorder.inputViews(0, inputs), "input views unavailable");
  OutputBlock output;
  output.fill(3.0f);
  auto outputs = output.views();
  std::array<const float*, 1> oneChannel{output.left[0].data()};
  outputs[0] = Recorder::Input(oneChannel.data(), 1, block);
  require(!recorder.write(0, inputs, outputs), "invalid output storage was accepted");
  recorder.stopWriting();
  const auto status = recorder.status();
  require(status.invalidOutput && !status.valid && status.callbacks == 1,
          "invalid output was not explicit");

  require(recorder.startWriting(), "writer did not reset for duplicate path test");
  outputs = output.views();
  outputs[2] = outputs[0];
  require(!recorder.write(0, inputs, outputs), "duplicate processor output was accepted");
  recorder.stopWriting();
  require(recorder.status().invalidOutput && !recorder.status().valid, "duplicate output hidden");

  require(recorder.startWriting(), "writer did not reset for stale input test");
  require(!recorder.write(0, recorder.inputViews(1), output.views()), "wrong input offset accepted");
  recorder.stopWriting();
  require(recorder.status().invalidInput && !recorder.status().valid, "wrong input offset hidden");

  require(recorder.startWriting(), "writer did not reset for finite check");
  require(recorder.inputViews(0, inputs), "finite-check input views unavailable");
  output.fill(4.0f);
  output.left[0][0] = std::numeric_limits<float>::quiet_NaN();
  require(!recorder.write(0, inputs, output.views()), "non-finite output was accepted");
  recorder.stopWriting();
  require(recorder.status().nonFinite && recorder.status().invalidOutput,
          "non-finite output was not explicit");
}

void testOrderingAndIsolation(const FixtureData& fixture) {
  Recorder recorder;
  require(recorder.prepare(fixture.view(), 48000, block, 4), "prepare failed");
  require(recorder.startWriting(), "writer did not start");

  Inputs inputs{};
  OutputBlock output;
  output.fill(11.0f);
  require(recorder.inputViews(0, inputs), "input views unavailable");
  require(!recorder.write(1, inputs, output.views()), "out-of-order callback was accepted");
  recorder.stopWriting();
  require(recorder.status().orderingError && !recorder.status().valid,
          "ordering error was not explicit");

  require(recorder.startWriting(), "writer did not restart");
  require(recorder.inputViews(3, inputs), "later input views unavailable");
  output.fill(21.0f);
  require(recorder.write(3, inputs, output.views()) == false,
          "cycle mixing callback unexpectedly succeeded");
  // The restart expects callback zero. Verify that the failed ordering state
  // cannot be used to smuggle callback three into the first frame slot.
  recorder.stopWriting();
  require(recorder.status().callbacks == 0 && recorder.status().orderingError,
          "failed ordering state accepted a later callback");

  require(recorder.startWriting(), "writer did not reset after ordering failure");
  require(recorder.inputViews(0, inputs), "reset input views unavailable");
  output.fill(31.0f);
  require(recorder.write(0, inputs, output.views()), "valid callback was rejected");
  recorder.stopWriting();
  const auto status = recorder.status();
  require(status.valid && status.partial && status.callbacks == 1, "partial window status changed");
  for (std::size_t lane = 0; lane < Recorder::laneCount; ++lane) {
    const auto capturedInput = recorder.capturedInput(lane);
    const auto capturedOutput = recorder.capturedOutput(lane);
    require(capturedInput.num_samples() == block && capturedOutput.num_samples() == block,
            "captured lane frame count changed");
    require(near(capturedOutput.channel_ptr(0)[0], 31.0f + static_cast<float>(lane * 100)),
            "lane output identity was mixed");
    require(near(capturedOutput.channel_ptr(1)[0], -31.0f - static_cast<float>(lane * 100)),
            "lane output channel identity was mixed");
    require(near(capturedInput.channel_ptr(0)[0],
                 (lane == 0 ? 1.0f : lane == 1 ? -0.75f : lane == 2 ? 0.5f : -0.25f) *
                     fixture.left[lane]),
            "captured input identity was mixed");
  }
}

void testCompletePartialNoStaleAndOverflow(const FixtureData& fixture) {
  Recorder recorder;
  require(recorder.prepare(fixture.view(), 48000, block, 4), "prepare failed");
  require(recorder.startWriting(), "writer did not start");
  Inputs inputs{};
  OutputBlock output;
  const auto capacity = recorder.status().capacityCallbacks;
  for (std::size_t callback = 0; callback < capacity; ++callback) {
    require(recorder.inputViews(callback, inputs), "full-window input views unavailable");
    output.fill(static_cast<float>(callback + 1));
    require(recorder.write(callback, inputs, output.views()), "full-window callback failed");
  }
  recorder.stopWriting();
  auto status = recorder.status();
  require(status.valid && status.complete && !status.partial && status.callbacks == capacity,
          "complete window status changed");

  require(recorder.startWriting(), "writer did not reset for partial window");
  require(recorder.inputViews(0, inputs), "partial-window input views unavailable");
  output.fill(91.0f);
  require(recorder.write(0, inputs, output.views()), "partial callback failed");
  recorder.stopWriting();
  status = recorder.status();
  require(status.valid && status.partial && !status.complete && status.callbacks == 1,
          "partial window was not reported");
  const auto fresh = recorder.capturedOutput(0);
  require(near(fresh.channel_ptr(0)[0], 91.0f), "stale output survived a reset");
  require(near(fresh.channel_ptr(0)[block - 1], 91.0f + static_cast<float>(block - 1)),
          "partial output ordering changed");

  Recorder overflow;
  require(overflow.prepare(fixture.view(), 48000, block, 4), "overflow prepare failed");
  require(overflow.startWriting(), "overflow writer did not start");
  require(overflow.inputViews(0, inputs), "overflow input views unavailable");
  output.fill(7.0f);
  require(overflow.write(0, inputs, output.views()), "overflow prefix failed");
  Inputs emptyInputs{};
  Outputs emptyOutputs{};
  require(!overflow.write(overflow.status().capacityCallbacks, emptyInputs, emptyOutputs),
          "overflow callback was accepted");
  overflow.stopWriting();
  status = overflow.status();
  require(status.overflow && status.overflowCallbacks == 1 && !status.valid,
          "overflow was not explicit");
}

} // namespace

int main() {
  try {
    FixtureData fixture;
    testPreparationAndShape(fixture);
    testAllShapes();
    testAliasingAndOverflow(fixture);
    testInvalidStorage(fixture);
    testOrderingAndIsolation(fixture);
    testCompletePartialNoStaleAndOverflow(fixture);
    std::cout << "a2 lane audio tests passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "a2 lane audio test failure: " << error.what() << '\n';
    return 1;
  }
}
