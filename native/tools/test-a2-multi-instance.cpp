#include "src/Processor.hpp"
#include "src/StandaloneLanes.hpp"
#include "A2Fixture.hpp"
#include "A2AdmissionReport.hpp"

#include <pulp/audio/buffer.hpp>
#include <pulp/format/headless.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <memory>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr std::size_t instanceCount = 4;
// Hold the input duration constant across host buffer sizes. The isolated
// reference always processes 128 frames, including after sibling teardown.
constexpr std::size_t referenceFrames = 128;
constexpr std::size_t warmFrames = 32768;
constexpr std::size_t continuationFrames = 1024;
constexpr std::array<std::size_t, 6> hostBlocks{32, 64, 128, 256, 512, 1024};
static_assert(warmFrames % referenceFrames == 0 && continuationFrames % referenceFrames == 0);
static_assert(std::all_of(hostBlocks.begin(), hostBlocks.end(), [](std::size_t size) {
  return size && warmFrames % size == 0 && continuationFrames % size == 0;
}));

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
  const auto options = processor.blockTierOptions(0);
  require(options && options->a2, "A2 fixture did not expose Lite and Full tiers");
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

std::vector<float> input(std::size_t instance, std::size_t block, std::size_t blockFrames) {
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
  const auto blockFrames = values.size() / 2;
  require(blockFrames && values.size() == blockFrames * 2, "unexpected A2 input size");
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

float peakDifference(std::span<const float> actual, std::span<const float> expected) {
  require(actual.size() == expected.size(), "A2 output lengths differ");
  float peak = 0.0f;
  for (std::size_t i = 0; i < actual.size(); ++i)
    peak = std::max(peak, std::abs(actual[i] - expected[i]));
  return peak;
}

void compare(std::span<const float> actual, std::span<const float> expected,
             const char* message) {
  if (peakDifference(actual, expected) > 1e-6f)
    throw std::runtime_error(message);
}

std::vector<float> renderSettled(const std::vector<std::uint8_t>& bytes, float modelSize, int rate) {
  auto host = seed(bytes, modelSize);
  host->prepare(rate, static_cast<int>(referenceFrames), 2, 2);
  std::vector<float> settled;
  for (std::size_t block = 0; block <= (warmFrames + continuationFrames) / referenceFrames; ++block)
    settled = process(*host, input(0, block, referenceFrames));
  host->release();
  return settled;
}

void checkTierControls() {
  using namespace t3k::fixtures;
  const auto bytes = [](const Json& root) {
    const auto text = root.dump();
    return std::vector<std::uint8_t>(text.begin(), text.end());
  };
  const auto load = [&](const Json& root) {
    auto host = std::make_unique<Host>(createTone3000);
    auto& rig = static_cast<t3k::Processor&>(*host->processor());
    rig.loadCatalogAsset(bytes(root), true, false);
    return host;
  };
  const auto verify = [&](const Json& root, float size, std::size_t expectedIndex,
                          t3k::A2Model::Kind expectedKind) {
    const auto data = bytes(root);
    auto source = seed(data, size);
    const auto saved = source->save_state();
    Host reopened(createTone3000);
    const auto generation = static_cast<t3k::Processor&>(*reopened.processor()).restoreGeneration();
    require(reopened.load_state(saved), "Could not restore intermediate A2 size");
    const auto& rig = static_cast<t3k::Processor&>(*reopened.processor());
    const auto options = rig.blockTierOptions(0);
    const auto restored = rig.blockSettings(0);
    const bool full = expectedKind == t3k::A2Model::Kind::Full;
    require(restored.has_value(), "Restored A2 block is missing");
    const auto selected = t3k::importA2Model(data, restored->modelSize);
    const auto expectedWeights = root.at("config").at("submodels").at(expectedIndex)
                                     .at("model").at("weights").get<std::vector<float>>();
    require(selected && selected->index == expectedIndex && selected->kind == expectedKind &&
                selected->weights == expectedWeights && options && options->a2 &&
                options->high() == full && options->low() != full && options->sizeFor(full) == size &&
                restored->modelSize == size && reopened.save_state() == saved &&
                rig.restoreGeneration() == generation + 1,
            "Restored A2 selection disagrees with its child or altered the saved value");
    for (const bool upper : {false, true}) {
      const auto child = t3k::importA2Model(data, options->sizeFor(upper));
      require(child && child->kind == (upper ? t3k::A2Model::Kind::Full : t3k::A2Model::Kind::Lite),
              "A2 action chose the wrong importer child");
    }
  };

  auto root = a2Container();
  auto& children = root["config"]["submodels"];
  const auto lite = children.at(0);
  const auto full = children.at(1);
  for (float size : {0.0f, 0.25f, std::nextafter(0.375f, 0.0f)})
    verify(root, size, 0, t3k::A2Model::Kind::Lite);
  for (float size : {0.375f, 1.0f})
    verify(root, size, 1, t3k::A2Model::Kind::Full);

  children = Json::array({full});
  auto single = load(root);
  const auto singleFull = static_cast<t3k::Processor&>(*single->processor()).blockTierOptions(0);
  require(singleFull && singleFull->a2 && !singleFull->selectable && singleFull->high(),
          "Single Full child lost its fixed quality or offers selectable tiers");
  children = Json::array({lite});
  children[0]["max_value"] = 1.0;
  auto singleLite = load(root);
  const auto singleLow = static_cast<t3k::Processor&>(*singleLite->processor()).blockTierOptions(0);
  require(singleLow && singleLow->a2 && !singleLow->selectable && singleLow->low(),
          "Single Lite child lost its fixed quality or offers selectable tiers");
  children = Json::array({full, lite});
  children[0]["max_value"] = 0.375;
  children[1]["max_value"] = 1.0;
  auto reversed = load(root);
  const auto& rig = static_cast<t3k::Processor&>(*reversed->processor());
  const auto initial = rig.blockSettings(0);
  const auto reversedOptions = rig.blockTierOptions(0);
  require(initial && initial->modelSize == 1.0f && reversedOptions && reversedOptions->low(),
          "Reversed A2 must start on Lite");
  verify(root, 0.25f, 0, t3k::A2Model::Kind::Full);
  verify(root, 0.375f, 1, t3k::A2Model::Kind::Lite);

  children = Json::array({lite, full, lite});
  children[0]["max_value"] = 0.7;
  children[1]["max_value"] = 0.9;
  children[2]["max_value"] = 1.0;
  children[2]["model"]["weights"][0] = -2.0f;
  // 0.7f is just below the double threshold. A Full button must round up.
  verify(root, 0.7f, 0, t3k::A2Model::Kind::Lite);
  verify(root, std::nextafter(0.7f, 1.0f), 1, t3k::A2Model::Kind::Full);
  verify(root, 0.95f, 2, t3k::A2Model::Kind::Lite);
  children[1]["max_value"] = 0.70000000001;
  auto narrow = load(root);
  const auto ends = static_cast<t3k::Processor&>(*narrow->processor()).blockTierOptions(0);
  require(ends && !ends->a2, "Unrepresentable A2 child must not enable Full");

  struct Generic : nam::SlimmableModel {
    void SetSlimmableSize(double) override {}
    std::vector<double> GetSlimmableSizeBreakpoints() const override { return {0.25, 0.5}; }
  } generic;
  const t3k::NamTiers sizes(&generic, Json{}, t3k::GpuEligibility::NonWaveNet);
  const auto low = sizes.at(0.0f), middle = sizes.at(0.25f), high = sizes.at(0.5f);
  require(low && middle && high && !low->a2 && low->low() && high->high() &&
              middle->selected == t3k::NamTierOptions::Selection::Intermediate &&
              !middle->low() && !middle->high(),
          "Generic size control must not label a middle child as an endpoint");

  const auto replace = [&](const char* name, const Json& first, float firstSize, const Json& second,
                           float expectedSize, std::size_t expectedIndex,
                           t3k::A2Model::Kind expectedKind) {
    auto host = load(first);
    auto& processor = static_cast<t3k::Processor&>(*host->processor());
    auto settings = processor.blockSettings(0);
    require(settings.has_value(), "Replacement fixture did not create a block");
    settings->modelSize = firstSize;
    require(processor.setBlockSettings(0, *settings), "Could not seed replacement tier");
    const auto target = processor.catalogReplaceTarget(0);
    require(target.has_value(), "Replacement fixture did not expose a target");
    const auto data = bytes(second);
    processor.loadCatalogAsset(data, true, false, target);
    const auto replaced = processor.blockSettings(0);
    const auto options = processor.blockTierOptions(0);
    require(replaced.has_value(), "Replacement lost the model block");
    const auto child = t3k::importA2Model(data, replaced->modelSize);
    const bool full = expectedKind == t3k::A2Model::Kind::Full;
    std::cout << name << " size " << firstSize << " -> " << replaced->modelSize
              << ", imported child " << (child ? std::to_string(child->index) : "missing")
              << (child ? (child->kind == t3k::A2Model::Kind::Full ? " Full" : " Lite") : "")
              << ", expected " << expectedSize << " child " << expectedIndex
              << (full ? " Full" : " Lite") << '\n';
    require(child && child->index == expectedIndex && child->kind == expectedKind,
            "Replacement imported the wrong child");
    require(replaced->modelSize == expectedSize, "Replacement stored the wrong model size");
    require(options && options->a2 && options->high() == full && options->low() != full,
            "Replacement tier controls disagree with the imported child");
  };
  auto normal = a2Container();
  auto reversedPair = a2Container();
  reversedPair["config"]["submodels"] = Json::array({full, lite});
  reversedPair["config"]["submodels"][0]["max_value"] = 0.375;
  reversedPair["config"]["submodels"][1]["max_value"] = 1.0;
  replace("normal -> reversed", normal, 0.0f, reversedPair, 1.0f, 1, t3k::A2Model::Kind::Lite);
  replace("reversed -> normal", reversedPair, 1.0f, normal, 0.0f, 0, t3k::A2Model::Kind::Lite);
  replace("normal -> reversed", normal, 1.0f, reversedPair, 0.0f, 0, t3k::A2Model::Kind::Full);
  replace("reversed -> normal", reversedPair, 0.25f, normal, 1.0f, 1, t3k::A2Model::Kind::Full);
  auto middleFull = a2Container();
  middleFull["config"]["submodels"] = Json::array({lite, full, lite});
  middleFull["config"]["submodels"][0]["max_value"] = 0.25;
  middleFull["config"]["submodels"][1]["max_value"] = 0.75;
  middleFull["config"]["submodels"][2]["max_value"] = 1.0;
  replace("middle -> normal", middleFull, 0.5f, normal, 0.5f, 1, t3k::A2Model::Kind::Full);
  replace("normal -> middle", normal, 1.0f, middleFull, 0.25f, 1, t3k::A2Model::Kind::Full);
  std::cout << "A2 tier controls passed strict thresholds, single, reversed, repeated and generic sizes.\n";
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

using Reference = std::array<std::vector<float>, instanceCount>;

Reference freezeReference(const std::vector<std::uint8_t>& state, float modelSize, int rate) {
  // Render one instance at a time before creating the subjects. Constant
  // chunking here makes size-dependent DSP errors visible in the comparison.
  Reference oracle;
  for (std::size_t i = 0; i < instanceCount; ++i) {
    Host host(createTone3000);
    require(host.load_state(state), "A2 reference rejected saved state");
    auto& processor = static_cast<t3k::Processor&>(*host.processor());
    const auto settings = processor.blockSettings(0);
    require(settings.has_value() && settings->modelSize == modelSize,
            "A2 reference restore changed the selected tier");
    host.prepare(rate, static_cast<int>(referenceFrames), 2, 2);
    for (std::size_t block = 0; block < (warmFrames + continuationFrames * 2) / referenceFrames; ++block) {
      const auto audio = process(host, input(i, block, referenceFrames));
      if (block * referenceFrames >= warmFrames)
        oracle[i].insert(oracle[i].end(), audio.begin(), audio.end());
    }
    require(oracle[i].size() == continuationFrames * 2 * 2, "Incomplete A2 reference");
    requireCpuA2Status(processor, rate, "A2 reference delivered GPU work or wrong PDC", false);
    host.release();
  }
  return oracle;
}

void runBlockSize(const std::vector<std::uint8_t>& bytes, const std::vector<std::uint8_t>& state,
                  float modelSize, int rate, std::size_t blockFrames, const Reference& reference) {
  const auto warmBlocks = warmFrames / blockFrames;
  const auto continuationBlocks = continuationFrames / blockFrames;
  const auto oracle = [&](std::size_t lane, std::size_t block) {
    return std::span<const float>(reference[lane]).subspan(block * blockFrames * 2, blockFrames * 2);
  };
  const auto signal = [blockFrames](std::size_t lane, std::size_t block) {
    return input(lane, block, blockFrames);
  };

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
      const auto values = signal(i, block);
      const auto actualAudio = process(*actual[i], values);
      if (block >= warmBlocks)
        compare(actualAudio, oracle(i, block - warmBlocks),
                "A2 instance diverged from its frozen isolated reference");
      requireCpuA2Status(static_cast<t3k::Processor&>(*actual[i]->processor()), rate,
                         "A2 subject delivered GPU work or wrong PDC");
    }
    // Four solo controls receive the same signal and must agree exactly. This
    // catches cross-instance shared history while keeping the model bytes and
    // tier identical across all controls.
    const auto soloInput = signal(0, block);
    const auto soloReference = process(*solo[0], soloInput);
    for (std::size_t i = 1; i < instanceCount; ++i)
      compare(process(*solo[i], soloInput), soloReference,
              "A2 same-input solo controls diverged");
    if (block >= warmBlocks) {
      const auto directAudio = process(*direct, signal(0, block));
      const auto bypassAudio = process(*bypass, signal(0, block));
      const auto directDifference = peakDifference(oracle(0, block - warmBlocks), directAudio);
      maxDirectDifference = std::max(maxDirectDifference, directDifference);
      // Restore and host SRC ramps must be settled below -95 dBFS before the
      // independent direct-control oracle is accepted.
      if (directDifference > 1.77828e-5f) {
        throw std::runtime_error("A2 restored audio disagreed with direct loaded control");
      }
      require(peakDifference(oracle(0, block - warmBlocks), bypassAudio) > 1e-7f,
              "A2 restored audio unexpectedly matched bypass control");
    } else {
      process(*direct, signal(0, block));
      process(*bypass, signal(0, block));
    }
  }

  // Divergent histories followed by identical input must remain divergent.
  // This is the focused regression for accidental shared delay lines.
  auto historyA = seed(bytes, modelSize);
  auto historyB = seed(bytes, modelSize);
  historyA->prepare(rate, static_cast<int>(blockFrames), 2, 2);
  historyB->prepare(rate, static_cast<int>(blockFrames), 2, 2);
  for (std::size_t block = 0; block < warmBlocks; ++block) {
    process(*historyA, signal(0, block));
    process(*historyB, signal(1, block));
  }
  const auto divergentA = process(*historyA, signal(0, warmBlocks));
  const auto divergentB = process(*historyB, signal(0, warmBlocks));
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
      const auto audio = process(*actual[i], signal(i, warmBlocks + continuationBlocks + block));
      const auto expectedAudio = oracle(i, continuationBlocks + block);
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
  std::cout << rate << " Hz / " << blockFrames << " frames A2 " << (modelSize == 0.0f ? "Lite" : "Full")
            << ": four independent CPU instances, divergent-history isolation, restore oracle and sibling teardown passed"
            << " (host_src_latency=" << expectedLatencyForRate(rate) << ", gpu_latency=0"
            << ", restore_direct_peak=" << maxDirectDifference << ")\n";
}

// Exercise the shared callback with real processors and one model, against
// independently rendered CPU oracles. This does not exercise an audio device.
void checkStandaloneLanes(const std::vector<std::uint8_t>& state, int rate, std::size_t frames,
                          const Reference& reference) {
  using Lanes = t3k::StandaloneLanes;
  static_assert(Lanes::count == instanceCount);
  std::array<HostPtr, instanceCount> hosts;
  std::array<pulp::audio::Buffer<float>, instanceCount> sources;
  Lanes::Processors processors{};
  Lanes::Inputs inputs{};
  pulp::format::PrepareContext setup;
  setup.sample_rate = rate;
  setup.max_buffer_size = static_cast<int>(frames);
  for (std::size_t i = 0; i < instanceCount; ++i) {
    hosts[i] = std::make_unique<Host>(createTone3000);
    require(hosts[i]->load_state(state), "Standalone lane restore failed");
    hosts[i]->prepare(rate, setup.max_buffer_size, 2, 2);
    processors[i] = hosts[i]->processor();
    sources[i].resize(2, frames);
    inputs[i] = std::as_const(sources[i]).view();
  }
  Lanes lanes;
  auto invalid = processors;
  invalid[3] = invalid[0];
  require(!lanes.prepare(invalid, setup), "Standalone accepted duplicate processors");
  invalid[3] = nullptr;
  require(!lanes.prepare(invalid, setup), "Standalone accepted a missing processor");
  require(lanes.prepare(processors, setup) && !lanes.output(0).num_samples(),
          "Unrendered Standalone audio was available");
  pulp::format::ProcessContext context;
  context.sample_rate = rate;
  context.num_samples = setup.max_buffer_size;
  for (std::size_t offset = 0; offset < warmFrames + continuationFrames; offset += frames) {
    context.position_samples = offset;
    for (std::size_t i = 0; i < instanceCount; ++i) {
      const auto data = input(i, offset / frames, frames);
      for (std::size_t j = 0; j < frames; ++j)
        for (std::size_t ch = 0; ch < 2; ++ch) sources[i].channel(ch)[j] = data[2 * j + ch];
    }
    require(lanes.process(inputs, context), "Standalone shared callback failed");
    if (offset < warmFrames) continue;
    for (std::size_t i = 0; i < instanceCount; ++i) {
      const auto out = lanes.output(i);
      require(out.num_samples() == frames && out.num_channels() == 2, "Wrong lane output size");
      for (std::size_t j = 0; j < frames; ++j)
        for (std::size_t ch = 0; ch < 2; ++ch)
          require(std::abs(out.channel(ch)[j] - reference[i][2 * (offset - warmFrames + j) + ch]) <= 1e-6f,
                  "Standalone output differed from independent playback");
    }
  }
  for (const auto* processor : processors)
    requireCpuA2Status(static_cast<const t3k::Processor&>(*processor), rate,
                       "Standalone CPU control delivered GPU work or wrong latency", false);
  // BufferView provides a channel-storage check as of the minimum SDK.
  // Reject malformed views before reading even the other, valid lanes.
  inputs[3] = Lanes::Input(nullptr, 2, frames);
  require(!lanes.process(inputs, context) && !lanes.output(0).num_samples(),
          "Missing channel array exposed stale samples");
  const float* malformed[] = {inputs[0].channel_ptr(0), nullptr};
  inputs[3] = Lanes::Input(malformed, 2, frames);
  require(!lanes.process(inputs, context) && !lanes.output(3).num_samples(),
          "Missing channel pointer accepted");
  inputs[3] = std::as_const(sources[3]).view();
  context.num_samples /= 2;
  require(!lanes.process(inputs, context) && !lanes.output(0).num_samples(),
          "Mismatched input exposed stale samples");
  inputs.fill(inputs[0].slice(0, frames / 2));
  require(lanes.process(inputs, context) && lanes.output(3).num_samples() == frames / 2,
          "Short shared input exposed stale samples");
  lanes.clear();
  require(!lanes.output(1).num_samples() && !lanes.process(inputs, context),
          "Cleared Standalone lanes accepted work");
  for (auto& host : hosts) host->release();
}

void runTierAtRate(const std::vector<std::uint8_t>& bytes, float modelSize, int rate) {
  auto source = seed(bytes, modelSize);
  const auto state = source->save_state();
  require(!state.empty(), "A2 source state was empty");
  source.reset();
  const auto reference = freezeReference(state, modelSize, rate);
  for (const auto frames : hostBlocks) {
    try {
      runBlockSize(bytes, state, modelSize, rate, frames, reference);
      checkStandaloneLanes(state, rate, frames, reference);
    } catch (const std::exception& error) {
      std::cerr << rate << " Hz / " << frames << " frames A2 "
                << (modelSize == 0.0f ? "Lite" : "Full") << ": ";
      throw;
    }
  }
}

void checkLaneExcitation() {
  require(std::abs(t3k::a2LaneExcitationScale(1, 0, 2, true) - 0.75f) < 1e-7f,
          "ordinary two-instance A2 lane excitation was modulated");
  require(std::abs(t3k::a2LaneExcitationScale(2, 0, 4, true) - 0.84375f) < 1e-7f &&
              std::abs(t3k::a2LaneExcitationScale(2, 2, 4, true) - 0.65625f) < 1e-7f,
          "four-instance A2 Walsh excitation changed its generated samples");
  require(std::abs(t3k::a2LaneExcitationScale(2, 0, 4, false) - 0.75f) < 1e-7f,
          "ordinary four-instance excitation was modulated without A2");
  std::array<float, 512> left{}, right{};
  const auto valid = [&] { return t3k::validLaneExcitation(true, instanceCount, left, right); };
  require(!valid(), "silent A2 input passed the rank check");
  for (std::size_t frame = 0; frame < left.size(); frame += 128)
    left[frame] = right[frame] = 0.5f;
  require(!valid(), "rank-one stereo impulses every 128 frames passed the rank check");
  require(t3k::validLaneExcitation(false, instanceCount, left, right), "A1 benchmark input was restricted");
  require(t3k::validLaneExcitation(true, 1, left, right), "isolated A2 input was restricted");
  require(t3k::validLaneExcitation(true, 2, left, right), "ordinary two-instance render was restricted");

  // Each phase can occur in a different callback. A stereo impulse that
  // cancels in mono cannot supply the missing direction.
  left.fill(0.0f);
  right.fill(0.0f);
  constexpr std::array<std::size_t, 4> frames{0, 129, 258, 387};
  for (const auto frame : frames) left[frame] = right[frame] = -0.5f;
  require(valid(), "resolvable sparse input in all four phases was rejected");
  for (const auto frame : frames) {
    right[frame] = 0.5f;
    require(!valid(), "stereo cancellation counted as a Walsh phase");
    right[frame] = -0.5f;
  }

  // Adjacent Float32 amplitudes bracketing 10^(-95/20) / (5/64).
  left[387] = right[387] = 0x1.dd5a6ep-13f;
  require(!valid(), "sub-threshold modulation passed at full scale");
  left[387] = right[387] = 0x1.dd5a70p-13f;
  require(valid(), "resolvable modulation just above the floor was rejected");
  right[387] = 0.0f;
  require(!valid(), "one-sided impulse bypassed the mono averaging factor");
  right[387] = left[387];
  left[4] = 2.0f;
  right[4] = -2.0f;
  require(!valid(), "the hotter stereo peak did not raise the modulation floor");
  left[387] = right[387] = 0x1.dd5a70p-12f;
  require(valid(), "resolvable modulation above the peak-relative floor was rejected");
  right.back() = std::numeric_limits<float>::quiet_NaN();
  require(!valid(), "nonfinite input passed after four valid phases");
}

void checkTelemetryContract() {
  const auto suffix = [](std::uint64_t dropouts, std::uint64_t protectedCpu) {
    std::ostringstream out;
    t3k::writeAggregateProtection(out, dropouts, protectedCpu);
    return out.str();
  };
  require(suffix(0, 0).empty(), "clean aggregate receipt changed");
  require(suffix(0, 7) == " total_dropout_blocks=0 total_protected_cpu_blocks=7",
          "protected CPU delivery without a dropout was hidden");
  require(suffix(1, 0) == " total_dropout_blocks=1 total_protected_cpu_blocks=0" &&
              suffix(2, 9) == " total_dropout_blocks=2 total_protected_cpu_blocks=9",
          "aggregate delivery counters changed");

  static_assert(t3k::a2ReferenceChainDelay == 768);
  require(t3k::hasAlignedA2Callbacks(1024, 512, 2),
          "aligned A2 callbacks were rejected");
  require(!t3k::hasAlignedA2Callbacks(1025, 512, 3),
          "incomplete final callback was accepted as a full measurement");
  require(!t3k::hasAlignedA2Callbacks(1024, 512, 3),
          "callback count mismatch was accepted");
  require(!t3k::hasAlignedA2Callbacks(0, 512, 0),
          "empty A2 telemetry was accepted");

  require(t3k::validA2ReferenceChainDelay(44100, 768) &&
              t3k::validA2ReferenceChainDelay(96000, 768) &&
              t3k::validA2ReferenceChainDelay(48000, 0),
          "the 768-frame A2 reference delay disagrees with the Python checker");
  require(!t3k::validA2ReferenceChainDelay(44100, 0) &&
              !t3k::validA2ReferenceChainDelay(48000, 256),
          "unsupported A2 reference delay was accepted");
  require(t3k::shouldBufferA2Timing(true, true) &&
              !t3k::shouldBufferA2Timing(false, true) &&
              !t3k::shouldBufferA2Timing(true, false),
          "ordinary timing exports retained A2-only digest buffering");

  require(t3k::supportsA2LaneAdmission(true, 4, true),
          "headless independent A2 lanes were rejected");
  require(!t3k::supportsA2LaneAdmission(false, 4, true),
          "hosted VST3 copies were accepted as independent A2 lanes");
  require(t3k::supportsA2LaneAdmission(true, 1, false) &&
              !t3k::supportsA2LaneAdmission(true, 4, false) &&
              !t3k::supportsA2LaneAdmission(false, 1, true) &&
              !t3k::supportsA2LaneAdmission(true, 2, true),
          "A2 evidence allowed a missing lane, unsupported count or unverified host");
}

void checkAdmissionReporting() {
  // The offline receipt derives delivered blocks and latency from this setup.
  constexpr auto config = t3k::a2::providerConfig;
  static_assert(config.lead == 5 && config.slots == 3 && config.maxInflight == 3 && config.ring == 8);
  using Status = t3k::Processor::GpuStatus;
  Status delivered{};
  delivered.requested = delivered.available = true;
  delivered.gpuStages = delivered.activeGpuStages = delivered.activeA2GpuStages = 1;
  delivered.a2LiteStages = 1;
  delivered.gpuBlocks = delivered.completedBlocks = 8;
  require(t3k::canReportA2Admission(delivered, true), "one delivered Lite stage should be reportable");
  require(t3k::hasFullWetA2Mix(-1.0f) && t3k::hasFullWetA2Mix(1.0f) &&
              !t3k::hasFullWetA2Mix(0.0f) && !t3k::hasFullWetA2Mix(0.5f),
          "A2 evidence accepted a dry or partially wet mix");
  require(!t3k::canReportA2Admission(delivered, false),
          "blocking or unmeasured A2 probe was reported as admission");
  delivered.a2LiteStages = 0;
  delivered.a2FullStages = 1;
  require(t3k::canReportA2Admission(delivered, true), "one delivered Full stage should be reportable");
  auto reject = [&](auto field, auto value) {
    auto changed = delivered;
    changed.*field = value;
    require(!t3k::canReportA2Admission(changed, true), "ambiguous or inactive A2 delivery was reportable");
  };
  reject(&Status::requested, false);
  reject(&Status::available, false);
  reject(&Status::a2Refusal, "delivery_stopped");
  auto early = delivered;
  early.a2Refusal = "early_callback";
  require(early.hasEarlyCallback() && !t3k::canReportA2Admission(early, true),
          "an early callback remained eligible for an admission receipt");
  reject(&Status::problem, "A2 GPU in use");
  reject(&Status::activeA2GpuStages, 0);
  reject(&Status::activeGpuStages, 0);
  reject(&Status::gpuStages, 2);
  reject(&Status::a2LiteStages, 1);
  reject(&Status::a2FullStages, 2);
  reject(&Status::cpuStages, 1);
  reject(&Status::primingStages, 1);
  reject(&Status::fallbackStages, 1);
  reject(&Status::mixedDeliveryHistory, true);
  reject(&Status::gpuBlocks, 0);
  reject(&Status::completedBlocks, 7);
  reject(&Status::completedBlocks, delivered.gpuBlocks + t3k::a2::providerConfig.lead + 1);
  reject(&Status::fallbackBlocks, 1);
  reject(&Status::dropoutBlocks, 1);
  reject(&Status::protectedCpuBlocks, 1);

  Status control{};
  control.available = true;
  control.cpuStages = control.a2LiteStages = 1;
  require(t3k::canReportA2Control(control) && !t3k::canReportA2Admission(control, true) &&
              !t3k::canReportA2Control(delivered), "CPU control and GPU admission must be distinct");
  control.requested = true;
  require(!t3k::canReportA2Control(control), "a GPU request cannot be a CPU control");
  control.requested = false;
  control.a2Refusal = "no_record";
  require(!t3k::canReportA2Control(control), "uncalibrated diagnostic reported as a control");
}

} // namespace

int main() {
  try {
    checkLaneExcitation();
    checkTelemetryContract();
    checkAdmissionReporting();
    checkTierControls();
    const auto bytes = fixtureBytes();
    for (const int rate : {44100, 48000, 96000}) {
      runTierAtRate(bytes, 0.0f, rate);
      runTierAtRate(bytes, 1.0f, rate);
    }
    checkFixtureMutationSensitivity(0.0f);
    checkFixtureMutationSensitivity(1.0f);
    std::cout << "A2 Lite/Full four-instance CPU matrix passed at 44.1/48/96 kHz, 32 through 1024 frames\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
