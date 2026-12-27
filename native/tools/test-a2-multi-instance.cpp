#include "src/Processor.hpp"
#include "A2Fixture.hpp"

#include <pulp/audio/buffer.hpp>
#include <pulp/format/headless.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr std::size_t instanceCount = 4;
constexpr std::size_t blockFrames = 128;
// Allow restored gain/resampler ramps to settle before comparing against the
// independently loaded direct oracle.  256 x 128 frames is still a short
// deterministic headless pre-roll and keeps the continuity bound meaningful.
constexpr std::size_t warmBlocks = 256;
constexpr std::size_t continuationBlocks = 4;

using Host = pulp::format::HeadlessHost;
using HostPtr = std::unique_ptr<Host>;

void require(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

std::unique_ptr<pulp::format::Processor> createTone3000() {
  return std::make_unique<t3k::Processor>(std::string{});
}

std::vector<std::uint8_t> fixtureBytes() {
  return t3k::fixtures::a2SignalBytes();
}

HostPtr seed(const std::vector<std::uint8_t>& bytes, float modelSize) {
  auto host = std::make_unique<Host>(createTone3000);
  auto& processor = static_cast<t3k::Processor&>(*host->processor());
  processor.loadCatalogAsset(bytes, true, false);
  require(processor.blockHasTiers(0), "A2 fixture did not expose Lite and Full tiers");
  auto settings = processor.blockSettings(0).value();
  settings.modelSize = modelSize;
  require(processor.setBlockSettings(0, settings), "Could not select A2 tier");
  require(processor.blockSettings(0)->modelSize == modelSize, "A2 tier selection was not retained");
  return host;
}

std::weak_ptr<const void> modelIdentity(Host& host) {
  const auto target = static_cast<t3k::Processor&>(*host.processor()).catalogReplaceTarget(0);
  require(target && !target->identity.expired(), "A2 instance has no model identity");
  return target->identity;
}

std::vector<float> input(std::size_t instance, std::size_t block) {
  std::vector<float> values(blockFrames * 2);
  for (std::size_t frame = 0; frame < blockFrames; ++frame) {
    const auto absolute = static_cast<float>(block * blockFrames + frame);
    const auto phase = absolute * (0.009f + static_cast<float>(instance) * 0.0017f);
    values[frame * 2] = (0.07f + static_cast<float>(instance) * 0.009f) * std::sin(phase);
    values[frame * 2 + 1] = (0.05f + static_cast<float>(instance) * 0.007f) * std::cos(phase * 1.6f);
  }
  return values;
}

std::vector<float> process(Host& host, const std::vector<float>& values) {
  require(values.size() == blockFrames * 2, "unexpected A2 input size");
  pulp::audio::Buffer<float> source(2, blockFrames), destination(2, blockFrames);
  for (std::size_t frame = 0; frame < blockFrames; ++frame) {
    source.channel(0)[frame] = values[frame * 2];
    source.channel(1)[frame] = values[frame * 2 + 1];
  }
  auto outputView = destination.view();
  const auto inputView = std::as_const(source).view();
  host.process(outputView, inputView);
  std::vector<float> output(blockFrames * 2);
  for (std::size_t frame = 0; frame < blockFrames; ++frame) {
    output[frame * 2] = destination.channel(0)[frame];
    output[frame * 2 + 1] = destination.channel(1)[frame];
    require(std::isfinite(output[frame * 2]) && std::isfinite(output[frame * 2 + 1]),
            "A2 instance produced non-finite audio");
  }
  return output;
}

int expectedLatencyForRate(int rate) {
  switch (rate) {
    case 44100: return 29;
    case 48000: return 0;
    case 96000: return 76;
    default: throw std::runtime_error("unexpected A2 verification rate");
  }
}

void requireCpuA2Status(const t3k::Processor& processor, int rate, const char* context,
                        bool expectedRequested = true) {
  const auto status = processor.gpuStatus();
  require(status.requested == expectedRequested, context);
  require(!status.available && !status.gpuEligibleStages && !status.gpuStages &&
              !status.gpuBlocks && !status.fallbackBlocks && !status.latencySamples &&
              !status.gpuActive() && status.cpuStages == 1,
          context);
  require(processor.latency_samples() == expectedLatencyForRate(rate), context);
}

float peakDifference(const std::vector<float>& actual, const std::vector<float>& expected) {
  require(actual.size() == expected.size(), "A2 output lengths differ");
  float peak = 0.0f;
  for (std::size_t i = 0; i < actual.size(); ++i)
    peak = std::max(peak, std::abs(actual[i] - expected[i]));
  return peak;
}

void compare(const std::vector<float>& actual, const std::vector<float>& expected,
             const char* message) {
  if (peakDifference(actual, expected) > 1e-6f)
    throw std::runtime_error(message);
}

std::vector<float> renderSettled(const std::vector<std::uint8_t>& bytes, float modelSize, int rate) {
  auto host = seed(bytes, modelSize);
  host->prepare(rate, static_cast<int>(blockFrames), 2, 2);
  std::vector<float> settled;
  for (std::size_t block = 0; block <= warmBlocks + continuationBlocks; ++block)
    settled = process(*host, input(0, block));
  host->release();
  return settled;
}

void checkFixtureMutationSensitivity(float modelSize) {
  constexpr int rate = 48000;
  const auto baseline = renderSettled(fixtureBytes(), modelSize, rate);
  const auto withoutDelayedTap = renderSettled(t3k::fixtures::a2SignalBytes(0.0f, 1.0f, 1.0f),
                                               modelSize, rate);
  const auto scaledHead = renderSettled(t3k::fixtures::a2SignalBytes(0.25f, 1.0f, 1.5f),
                                        modelSize, rate);
  const auto delayedDifference = peakDifference(baseline, withoutDelayedTap);
  const auto scaleDifference = peakDifference(baseline, scaledHead);
  require(delayedDifference > 1e-6f,
          "A2 fixture delayed-tap mutation did not change settled continuation");
  require(scaleDifference > 1e-5f,
          "A2 fixture scale mutation did not materially change settled continuation");
  std::cout << "48000 Hz A2 " << (modelSize == 0.0f ? "Lite" : "Full")
            << ": fixture mutation sensitivity passed"
            << " (zero_delayed_tap_peak=" << delayedDifference
            << ", scaled_head_peak=" << scaleDifference << ")\n";
}

void runTierAtRate(const std::vector<std::uint8_t>& bytes, float modelSize, int rate) {
  auto source = seed(bytes, modelSize);
  const auto state = source->save_state();
  require(!state.empty(), "A2 source state was empty");
  source.reset();

  using Block = std::vector<float>;
  // Render all references to completion before constructing subjects.  This
  // freezes the oracle and prevents a shared live reference from masking
  // cross-instance history or teardown bugs.
  std::array<HostPtr, instanceCount> expected;
  std::array<std::array<Block, continuationBlocks * 2>, instanceCount> oracle{};
  for (std::size_t i = 0; i < instanceCount; ++i) {
    expected[i] = std::make_unique<Host>(createTone3000);
    require(expected[i]->load_state(state), "A2 reference rejected saved state");
    auto& processor = static_cast<t3k::Processor&>(*expected[i]->processor());
    const auto settings = processor.blockSettings(0);
    require(settings.has_value() && settings->modelSize == modelSize,
            "A2 reference restore changed the selected tier");
    expected[i]->prepare(rate, static_cast<int>(blockFrames), 2, 2);
    for (std::size_t block = 0; block < warmBlocks + continuationBlocks * 2; ++block) {
      const auto audio = process(*expected[i], input(i, block));
      if (block >= warmBlocks)
        oracle[i][block - warmBlocks] = audio;
    }
    requireCpuA2Status(processor, rate, "A2 reference delivered GPU work or wrong PDC", false);
  }
  for (auto& host : expected) {
    host->release();
    host.reset();
  }

  std::array<HostPtr, instanceCount> actual, solo;
  std::array<std::weak_ptr<const void>, instanceCount> identities;
  for (std::size_t i = 0; i < instanceCount; ++i) {
    actual[i] = std::make_unique<Host>(createTone3000);
    solo[i] = std::make_unique<Host>(createTone3000);
    require(actual[i]->load_state(state) && solo[i]->load_state(state),
            "A2 independent instance rejected saved state");
    auto& actualProcessor = static_cast<t3k::Processor&>(*actual[i]->processor());
    auto& soloProcessor = static_cast<t3k::Processor&>(*solo[i]->processor());
    const auto actualSettings = actualProcessor.blockSettings(0);
    const auto soloSettings = soloProcessor.blockSettings(0);
    require(actualSettings.has_value() && soloSettings.has_value() &&
                actualSettings->modelSize == modelSize && soloSettings->modelSize == modelSize,
            "A2 restore changed the selected tier");
    // Keep the explicit GPU preference path CPU-safe until a reviewed A2
    // provider exists. This is a preference/eligibility assertion only.
    actualProcessor.setGpuRequested(true);
    actual[i]->prepare(rate, static_cast<int>(blockFrames), 2, 2);
    solo[i]->prepare(rate, static_cast<int>(blockFrames), 2, 2);
    identities[i] = modelIdentity(*actual[i]);
    for (std::size_t previous = 0; previous < i; ++previous)
      require(identities[i].lock() != identities[previous].lock(),
              "A2 instances shared model identity");
  }

  // A freshly loaded direct control is the independent restore oracle.  A
  // cleared control supplies a settled bypass oracle after restore ramps.
  auto direct = seed(bytes, modelSize);
  direct->prepare(rate, static_cast<int>(blockFrames), 2, 2);
  auto bypass = std::make_unique<Host>(createTone3000);
  require(bypass->load_state(state), "A2 bypass control rejected saved state");
  auto& bypassProcessor = static_cast<t3k::Processor&>(*bypass->processor());
  bypassProcessor.clearBlocks();
  bypass->prepare(rate, static_cast<int>(blockFrames), 2, 2);
  float maxDirectDifference = 0.0f;

  for (std::size_t block = 0; block < warmBlocks + continuationBlocks; ++block) {
    for (std::size_t i = 0; i < instanceCount; ++i) {
      const auto values = input(i, block);
      const auto actualAudio = process(*actual[i], values);
      if (block >= warmBlocks)
        compare(actualAudio, oracle[i][block - warmBlocks],
                "A2 instance diverged from its frozen isolated reference");
      requireCpuA2Status(static_cast<t3k::Processor&>(*actual[i]->processor()), rate,
                         "A2 subject delivered GPU work or wrong PDC");
    }
    // Four solo controls receive the same signal and must agree exactly. This
    // catches cross-instance shared history while keeping the model bytes and
    // tier identical across all controls.
    const auto soloInput = input(0, block);
    const auto soloReference = process(*solo[0], soloInput);
    for (std::size_t i = 1; i < instanceCount; ++i)
      compare(process(*solo[i], soloInput), soloReference,
              "A2 same-input solo controls diverged");
    if (block >= warmBlocks) {
      const auto directAudio = process(*direct, input(0, block));
      const auto bypassAudio = process(*bypass, input(0, block));
      const auto directDifference = peakDifference(oracle[0][block - warmBlocks], directAudio);
      maxDirectDifference = std::max(maxDirectDifference, directDifference);
      // Restore and host SRC ramps must be settled below -95 dBFS before the
      // independent direct-control oracle is accepted.
      if (directDifference > 1.77828e-5f) {
        throw std::runtime_error("A2 restored audio disagreed with direct loaded control");
      }
      require(peakDifference(oracle[0][block - warmBlocks], bypassAudio) > 1e-7f,
              "A2 restored audio unexpectedly matched bypass control");
    } else {
      process(*direct, input(0, block));
      process(*bypass, input(0, block));
    }
  }

  // Divergent histories followed by identical input must remain divergent.
  // This is the focused regression for accidental shared delay lines.
  auto historyA = seed(bytes, modelSize);
  auto historyB = seed(bytes, modelSize);
  historyA->prepare(rate, static_cast<int>(blockFrames), 2, 2);
  historyB->prepare(rate, static_cast<int>(blockFrames), 2, 2);
  for (std::size_t block = 0; block < warmBlocks; ++block) {
    process(*historyA, input(0, block));
    process(*historyB, input(1, block));
  }
  const auto divergentA = process(*historyA, input(0, warmBlocks));
  const auto divergentB = process(*historyB, input(0, warmBlocks));
  require(peakDifference(divergentA, divergentB) > 1e-7f,
          "A2 divergent histories collapsed to shared state");
  requireCpuA2Status(static_cast<t3k::Processor&>(*historyA->processor()), rate,
                     "A2 history A delivered GPU work or wrong PDC", false);
  requireCpuA2Status(static_cast<t3k::Processor&>(*historyB->processor()), rate,
                     "A2 history B delivered GPU work or wrong PDC", false);

  const auto released = identities[1];
  actual[1]->release();
  actual[1].reset();
  require(released.expired(), "A2 sibling teardown retained its model identity");
  for (std::size_t block = 0; block < continuationBlocks; ++block) {
    for (std::size_t i : {0u, 2u, 3u}) {
      const auto audio = process(*actual[i], input(i, warmBlocks + continuationBlocks + block));
      const auto expectedAudio = oracle[i][continuationBlocks + block];
      compare(audio, expectedAudio, "A2 surviving instance changed after sibling teardown");
      requireCpuA2Status(static_cast<t3k::Processor&>(*actual[i]->processor()), rate,
                         "A2 surviving instance delivered GPU work after teardown");
    }
  }
  for (auto& host : solo) host->release();
  for (auto& host : actual) {
    if (host) host->release();
  }
  direct->release();
  bypass->release();
  historyA->release();
  historyB->release();
  std::cout << rate << " Hz A2 " << (modelSize == 0.0f ? "Lite" : "Full")
            << ": four independent CPU instances, divergent-history isolation, restore oracle and sibling teardown passed"
            << " (host_src_latency=" << expectedLatencyForRate(rate) << ", gpu_latency=0"
            << ", restore_direct_peak=" << maxDirectDifference << ")\n";
}

} // namespace

int main() {
  try {
    const auto bytes = fixtureBytes();
    for (const int rate : {44100, 48000, 96000}) {
      runTierAtRate(bytes, 0.0f, rate);
      runTierAtRate(bytes, 1.0f, rate);
    }
    checkFixtureMutationSensitivity(0.0f);
    checkFixtureMutationSensitivity(1.0f);
    std::cout << "A2 Lite/Full four-instance CPU matrix passed at 44.1/48/96 kHz\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
