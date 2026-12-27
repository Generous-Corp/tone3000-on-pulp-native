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
constexpr std::size_t warmBlocks = 32;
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

void runTierAtRate(const std::vector<std::uint8_t>& bytes, float modelSize, int rate) {
  auto source = seed(bytes, modelSize);
  const auto state = source->save_state();
  require(!state.empty(), "A2 source state was empty");
  source.reset();

  std::array<HostPtr, instanceCount> expected, actual, solo;
  std::array<std::weak_ptr<const void>, instanceCount> identities;
  for (std::size_t i = 0; i < instanceCount; ++i) {
    expected[i] = std::make_unique<Host>(createTone3000);
    actual[i] = std::make_unique<Host>(createTone3000);
    solo[i] = std::make_unique<Host>(createTone3000);
    require(expected[i]->load_state(state) && actual[i]->load_state(state) && solo[i]->load_state(state),
            "A2 independent instance rejected saved state");
    auto& expectedProcessor = static_cast<t3k::Processor&>(*expected[i]->processor());
    auto& actualProcessor = static_cast<t3k::Processor&>(*actual[i]->processor());
    auto& soloProcessor = static_cast<t3k::Processor&>(*solo[i]->processor());
    require(expectedProcessor.blockSettings(0)->modelSize == modelSize &&
                actualProcessor.blockSettings(0)->modelSize == modelSize &&
                soloProcessor.blockSettings(0)->modelSize == modelSize,
            "A2 restore changed the selected tier");
    // Keep the explicit GPU preference path CPU-safe until a reviewed A2
    // provider exists. This is a preference/eligibility assertion only.
    actualProcessor.setGpuRequested(true);
    expected[i]->prepare(rate, static_cast<int>(blockFrames), 2, 2);
    actual[i]->prepare(rate, static_cast<int>(blockFrames), 2, 2);
    solo[i]->prepare(rate, static_cast<int>(blockFrames), 2, 2);
    const auto status = actualProcessor.gpuStatus();
    require(!status.gpuStages && !status.gpuBlocks && status.cpuStages == 1 &&
                !status.fallbackBlocks && !status.latencySamples && !status.gpuActive(),
            "A2 multi-instance regression observed a GPU stage or fallback");
    require(actualProcessor.latency_samples() == expectedProcessor.latency_samples() &&
                actualProcessor.latency_samples() == soloProcessor.latency_samples(),
            "A2 host SRC/DPC latency differed between independent instances");
    identities[i] = modelIdentity(*actual[i]);
    for (std::size_t previous = 0; previous < i; ++previous)
      require(identities[i].lock() != identities[previous].lock(),
              "A2 instances shared model identity");
  }

  using Block = std::vector<float>;
  std::array<std::array<Block, continuationBlocks>, instanceCount> continuation{};
  for (std::size_t block = 0; block < warmBlocks + continuationBlocks; ++block) {
    for (std::size_t i = 0; i < instanceCount; ++i) {
      const auto values = input(i, block);
      const auto expectedAudio = process(*expected[i], values);
      const auto actualAudio = process(*actual[i], values);
      compare(actualAudio, expectedAudio, "A2 instance diverged from its isolated reference");
      if (block >= warmBlocks) continuation[i][block - warmBlocks] = expectedAudio;
    }
    // Four solo controls receive the same signal and must agree exactly. This
    // catches cross-instance shared history while keeping the model bytes and
    // tier identical across all controls.
    const auto soloInput = input(0, block);
    const auto soloReference = process(*solo[0], soloInput);
    for (std::size_t i = 1; i < instanceCount; ++i)
      compare(process(*solo[i], soloInput), soloReference,
              "A2 same-input solo controls diverged");
  }
  for (std::size_t i = 0; i < instanceCount; ++i)
    for (std::size_t j = 0; j < i; ++j)
      require(peakDifference(continuation[i][0], continuation[j][0]) > 1e-7f,
              "A2 independent inputs produced identical audio");

  const auto released = identities[1];
  actual[1]->release();
  actual[1].reset();
  require(released.expired(), "A2 sibling teardown retained its model identity");
  for (std::size_t block = 0; block < continuationBlocks; ++block) {
    for (std::size_t i : {0u, 2u, 3u}) {
      const auto audio = process(*actual[i], input(i, warmBlocks + continuationBlocks + block));
      require(std::any_of(audio.begin(), audio.end(), [](float sample) { return std::abs(sample) > 1e-7f; }),
              "A2 surviving instance became silent after sibling teardown");
      // The isolated reference advances from the same pre-teardown history.
      const auto expectedAudio = process(*expected[i], input(i, warmBlocks + continuationBlocks + block));
      compare(audio, expectedAudio, "A2 surviving instance changed after sibling teardown");
    }
  }
  for (auto& host : solo) host->release();
  std::cout << rate << " Hz A2 " << (modelSize == 0.0f ? "Lite" : "Full")
            << ": four independent CPU instances, same-input controls, restore and sibling teardown passed"
            << " (host_src_latency="
            << static_cast<t3k::Processor&>(*expected[0]->processor()).latency_samples() << ", gpu_latency=0)\n";
}

} // namespace

int main() {
  try {
    const auto bytes = fixtureBytes();
    for (const int rate : {44100, 48000, 96000}) {
      runTierAtRate(bytes, 0.0f, rate);
      runTierAtRate(bytes, 1.0f, rate);
    }
    std::cout << "A2 Lite/Full four-instance CPU matrix passed at 44.1/48/96 kHz\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
