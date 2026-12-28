#include "src/Processor.hpp"
#include "A2Fixture.hpp"

#include <pulp/audio/buffer.hpp>
#include <pulp/format/headless.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

constexpr std::size_t instanceCount = 4;
constexpr std::size_t blockFrames = 128;
// Restored CPU rigs ramp wet and gain, then the filter history settles.
// Compare the original against the restored host over every block thereafter.
constexpr std::size_t warmBlocks = 256;
constexpr std::size_t continuationBlocks = 4;

void require(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

using Host = pulp::format::HeadlessHost;
using HostPtr = std::unique_ptr<Host>;

// Keep this diagnostic independent of any user's editor preference file.
std::unique_ptr<pulp::format::Processor> createDeterministicTone3000() {
  return std::make_unique<t3k::Processor>(std::string{});
}

// Derive expectations from the input NAM, independently of the editor options.
// The pinned A1 has no breakpoints. A container can have Lite at either end
// or only in the middle, and multiple children may share a kind.
struct ModelFixture {
  std::filesystem::path path;
  std::vector<std::uint8_t> bytes;
  bool tiered = false;
  std::optional<t3k::A2Model::Kind> fixedQuality;
  std::optional<std::size_t> liteIndex;

  static std::vector<std::uint8_t> read(const std::filesystem::path& file) {
    require(std::filesystem::is_regular_file(file), "model path is not a regular file");
    std::ifstream input(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
  }

  explicit ModelFixture(const std::filesystem::path& file) : ModelFixture(read(file)) { path = file; }

  explicit ModelFixture(std::vector<std::uint8_t> data) : bytes(std::move(data)) {
    require(!bytes.empty(), "could not read model fixture");
    const auto document = nlohmann::json::parse(bytes);
    const auto dsp = nam::get_dsp(document);
    const auto* slim = dynamic_cast<const nam::SlimmableModel*>(dsp.get());
    if (!slim) return;
    const auto limits = slim->GetSlimmableSizeBreakpoints();
    tiered = std::any_of(limits.begin(), limits.end(), [](double x) { return x > 0 && x <= 1; });
    const auto first = t3k::importA2Model(bytes, 0.0f);
    if (!tiered) {
      if (first && document.at("architecture") == "SlimmableContainer") fixedQuality = first->kind;
      return;
    }
    if (!first) return; // Generic size endpoints.
    const auto probe = [&](float size) {
      const auto other = t3k::importA2Model(bytes, size);
      require(other.has_value(), "could not import A2 fixture child");
      if (other->kind != first->kind)
        liteIndex = first->kind == t3k::A2Model::Kind::Lite ? first->index : other->index;
    };
    probe(1.0f);
    for (double limit : limits) {
      if (liteIndex) break;
      if (limit <= 0 || limit > 1) continue;
      const float size = static_cast<float>(limit);
      probe(size < limit ? std::nextafter(size, 1.0f) : size);
    }
  }

  void check(const t3k::Processor& processor, const char* message) const {
    const auto settings = processor.blockSettings(0);
    const auto options = processor.blockTierOptions(0);
    require(processor.blockIsModel(0) && settings && options.has_value() == (tiered || fixedQuality) &&
                (options && options->selectable) == tiered, message);
    if (fixedQuality) {
      require(options->a2 && (*fixedQuality == t3k::A2Model::Kind::Full ? options->high() : options->low()),
              message);
    }
    if (tiered) {
      require(options->a2 == liteIndex.has_value() &&
                  options->selected == t3k::NamTierOptions::Selection::Low &&
                  options->sizeFor(false) == settings->modelSize, message);
      if (!liteIndex) require(options->sizeFor(true) == 1.0f, message);
    }
    if (liteIndex) {
      const auto selected = t3k::importA2Model(bytes, settings->modelSize);
      require(selected && selected->index == *liteIndex && selected->kind == t3k::A2Model::Kind::Lite,
              message);
    } else {
      require(settings->modelSize == 0.0f, message);
    }
  }
};

struct Instance {
  HostPtr host;
  std::vector<std::uint8_t> state;
  std::weak_ptr<const void> model;
};

std::vector<float> makeInput(std::size_t instance, std::size_t block) {
  std::vector<float> input(blockFrames * 2);
  for (std::size_t frame = 0; frame < blockFrames; ++frame) {
    const auto absolute = static_cast<float>(block * blockFrames + frame);
    const auto phase = absolute * (0.011f + static_cast<float>(instance) * 0.002f);
    input[frame * 2] = (0.08f + static_cast<float>(instance) * 0.01f) * std::sin(phase);
    input[frame * 2 + 1] = (0.06f + static_cast<float>(instance) * 0.008f) *
                           std::cos(phase * 1.7f);
  }
  return input;
}

std::vector<float> processBlock(Host& host, const std::vector<float>& input) {
  require(input.size() == blockFrames * 2, "unexpected input block size");
  pulp::audio::Buffer<float> source(2, blockFrames), destination(2, blockFrames);
  for (std::size_t frame = 0; frame < blockFrames; ++frame) {
    source.channel(0)[frame] = input[frame * 2];
    source.channel(1)[frame] = input[frame * 2 + 1];
  }
  auto outputView = destination.view();
  const auto inputView = std::as_const(source).view();
  host.process(outputView, inputView);
  std::vector<float> output(blockFrames * 2);
  for (std::size_t frame = 0; frame < blockFrames; ++frame) {
    output[frame * 2] = destination.channel(0)[frame];
    output[frame * 2 + 1] = destination.channel(1)[frame];
    require(std::isfinite(output[frame * 2]) && std::isfinite(output[frame * 2 + 1]),
            "non-finite audio from a headless instance");
  }
  return output;
}

float peakDifference(const std::vector<float>& actual, const std::vector<float>& expected) {
  require(actual.size() == expected.size(), "different output lengths");
  float peak = 0.0f;
  for (std::size_t index = 0; index < actual.size(); ++index)
    peak = std::max(peak, std::abs(actual[index] - expected[index]));
  return peak;
}

void compare(const std::vector<float>& actual, const std::vector<float>& expected,
             const char* message) {
  const auto peak = peakDifference(actual, expected);
  if (peak > 1e-6f)
    throw std::runtime_error(std::string(message) + " peak=" + std::to_string(peak));
}

HostPtr restore(const ModelFixture& model, const std::vector<std::uint8_t>& state) {
  auto host = std::make_unique<Host>(createDeterministicTone3000);
  require(host->load_state(state), "fresh instance rejected saved state");
  auto& processor = static_cast<t3k::Processor&>(*host->processor());
  model.check(processor, "restored control disagrees with fixture tier");
  host->prepare(48000, static_cast<int>(blockFrames), 2, 2);
  require(host->save_state() == state, "fresh instance changed saved state after prepare");
  return host;
}

HostPtr restoreWithGains(const ModelFixture& model, const std::vector<std::uint8_t>& state,
                         float input, float output) {
  auto host = std::make_unique<Host>(createDeterministicTone3000);
  require(host->load_state(state), "gain control rejected saved state");
  auto& processor = static_cast<t3k::Processor&>(*host->processor());
  model.check(processor, "gain control disagrees with fixture tier");
  auto settings = processor.blockSettings(0);
  require(settings.has_value(), "gain control lost its model block");
  settings->input = input;
  settings->output = output;
  require(processor.setBlockSettings(0, *settings), "gain control settings failed");
  host->prepare(48000, static_cast<int>(blockFrames), 2, 2);
  return host;
}

HostPtr makeDirect(const ModelFixture& model, std::size_t index, bool enabled = true) {
  auto host = std::make_unique<Host>(createDeterministicTone3000);
  auto& processor = static_cast<t3k::Processor&>(*host->processor());
  // These unpaced, sample-exact lifecycle controls require zero GPU delay.
  processor.setGpuRequested(false);
  processor.loadModel(model.path);
  auto settings = processor.blockSettings(0);
  require(settings.has_value(), "direct control did not create a block");
  settings->enabled = enabled;
  settings->input = 0.42f + static_cast<float>(index) * 0.04f;
  settings->output = 0.58f - static_cast<float>(index) * 0.03f;
  require(processor.setBlockSettings(0, *settings), "direct control settings failed");
  model.check(processor, "direct control disagrees with fixture tier");
  host->prepare(48000, static_cast<int>(blockFrames), 2, 2);
  return host;
}

std::weak_ptr<const void> modelIdentity(Host& host) {
  const auto target = static_cast<t3k::Processor&>(*host.processor()).catalogReplaceTarget(0);
  require(target && !target->identity.expired(), "missing live model");
  return target->identity;
}

void unload(HostPtr& host) {
  const auto model = modelIdentity(*host);
  host->release();
  host.reset();
  require(model.expired(), "host destruction retained model state");
}

int checkFixedA2(bool full) {
  using namespace t3k::fixtures;
  auto root = a2Container();
  auto& children = root["config"]["submodels"];
  auto child = children.at(full ? 1 : 0);
  child["max_value"] = 1.0;
  children = Json::array({std::move(child)});
  const auto serialized = root.dump();
  const ModelFixture model(std::vector<std::uint8_t>(serialized.begin(), serialized.end()));
  const char* quality = full ? "A2-Full" : "A2-Lite";
  const auto checkQuality = [&](const t3k::Processor& processor) {
    const auto options = processor.blockTierOptions(0);
    require(options && options->a2 && !options->selectable && (full ? options->high() : options->low()),
            "single-child model did not report its fixed quality");
  };

  Host host(createDeterministicTone3000);
  auto& processor = static_cast<t3k::Processor&>(*host.processor());
  processor.setGpuRequested(false);
  processor.loadCatalogAsset(model.bytes, true, false);
  checkQuality(processor);
  model.check(processor, "diagnostic rejected fixed A2 quality");
  auto restored = restore(model, host.save_state());
  checkQuality(static_cast<t3k::Processor&>(*restored->processor()));
  unload(restored);
  std::cout << quality << " passed the direct and restored diagnostic with fixed quality\n";
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 3 && std::string_view(argv[1]) == "--check-fixed-a2") {
    const std::string_view quality = argv[2];
    if (quality == "lite" || quality == "full") {
      try {
        return checkFixedA2(quality == "full");
      } catch (const std::exception& error) {
        std::cerr << "Fixed A2 " << quality << " check failed: " << error.what() << '\n';
        return 1;
      }
    }
  }
  if (argc != 2) {
    std::cerr << "Usage: " << argv[0] << " model.nam | --check-fixed-a2 lite|full\n";
    return 2;
  }
  try {
    const ModelFixture model(argv[1]);

    std::array<Instance, instanceCount> instances;
    std::array<HostPtr, instanceCount> controls, bypass;
    using Blocks = std::array<std::vector<float>, continuationBlocks>;
    std::array<Blocks, instanceCount> settled, continuation;
    const auto requireSignal = [](const std::vector<float>& samples) {
      require(std::any_of(samples.begin(), samples.end(),
                          [](float sample) { return std::abs(sample) > 1e-5f; }),
              "silent reference cannot prove model continuity");
    };

    // Freeze each lane's expected settled output in an isolated host before any
    // concurrent instances exist. This catches shared gain or model state that
    // could make every concurrently rendered lane agree with the same corruption.
    for (std::size_t i = 0; i < instanceCount; ++i) {
      auto isolated = makeDirect(model, i);
      for (std::size_t block = 0; block < warmBlocks + continuationBlocks; ++block) {
        auto output = processBlock(*isolated, makeInput(i, block));
        if (block < warmBlocks) continue;
        requireSignal(output);
        settled[i][block - warmBlocks] = std::move(output);
      }
      unload(isolated);
    }

    for (std::size_t i = 0; i < instanceCount; ++i) {
      auto& lane = instances[i];
      lane.host = makeDirect(model, i);
      bypass[i] = makeDirect(model, i, false);
      lane.model = modelIdentity(*lane.host);
      lane.state = lane.host->save_state();
      require(!lane.state.empty(), "instance did not save state");
      controls[i] = restore(model, lane.state);
      require(modelIdentity(*controls[i]).lock() != lane.model.lock(),
              "restored model aliases the original");
      for (std::size_t j = 0; j < i; ++j) {
        require(lane.state != instances[j].state, "per-instance controls did not affect state");
        require(lane.model.lock() != instances[j].model.lock(), "instances share model state");
      }
    }

    for (std::size_t block = 0; block < warmBlocks + continuationBlocks; ++block) {
      for (std::size_t i = 0; i < instanceCount; ++i) {
        const auto input = makeInput(i, block);
        auto original = processBlock(*instances[i].host, input);
        const auto restored = processBlock(*controls[i], input);
        const auto dry = processBlock(*bypass[i], input);
        if (block < warmBlocks) continue;
        requireSignal(original);
        requireSignal(dry);
        require(peakDifference(original, dry) > 1e-4f, "render indistinguishable from NAM bypass");
        compare(original, settled[i][block - warmBlocks],
                "direct audio diverged from its isolated reference");
        compare(restored, settled[i][block - warmBlocks],
                "restored audio diverged from its isolated reference");
      }
    }
    for (std::size_t i = 0; i < instanceCount; ++i)
      for (std::size_t j = 0; j < i; ++j)
        require(peakDifference(settled[i][0], settled[j][0]) > 1e-4f,
                "distinct instances produced identical audio");
    std::cout << "four same-model instances matched restored controls and differed from bypass\n";

    // A model that emits a fixed waveform can satisfy replay and bypass checks
    // when each lane has different gains. Freeze isolated references for both
    // exact input sequences before running the simultaneous probes, then compare
    // every divergent continuation block against its own reference.
    {
      auto referenceA = restore(model, instances[0].state);
      auto referenceB = restore(model, instances[0].state);
      for (std::size_t block = 0; block < warmBlocks; ++block) {
        const auto input = makeInput(0, block);
        compare(processBlock(*referenceB, input), processBlock(*referenceA, input),
                "identical input histories diverged before the control");
      }
      Blocks expectedA, expectedB;
      for (std::size_t block = 0; block < continuationBlocks; ++block) {
        expectedA[block] = processBlock(*referenceA, makeInput(0, warmBlocks + block));
        expectedB[block] = processBlock(*referenceB, makeInput(1, warmBlocks + block));
        requireSignal(expectedA[block]);
        requireSignal(expectedB[block]);
        require(peakDifference(expectedA[block], expectedB[block]) > 1e-4f,
                "same-settings reference ignored distinct input histories");
      }
      unload(referenceA);
      unload(referenceB);

      auto inputProbeA = restore(model, instances[0].state);
      auto inputProbeB = restore(model, instances[0].state);
      for (std::size_t block = 0; block < warmBlocks; ++block) {
        const auto input = makeInput(0, block);
        processBlock(*inputProbeA, input);
        processBlock(*inputProbeB, input);
      }
      for (std::size_t block = 0; block < continuationBlocks; ++block) {
        compare(processBlock(*inputProbeA, makeInput(0, warmBlocks + block)), expectedA[block],
                "input A diverged from its isolated continuation reference");
        compare(processBlock(*inputProbeB, makeInput(1, warmBlocks + block)), expectedB[block],
                "input B diverged from its isolated continuation reference");
      }
      unload(inputProbeA);
      unload(inputProbeB);
    }

    // Same-input controls that vary exactly one gain must settle to different
    // audio. Freeze each gain configuration independently before creating the
    // simultaneous probes so a shared last-applied gain cannot hide a mismatch.
    {
      const auto& base = static_cast<t3k::Processor&>(*instances[0].host->processor());
      const auto baseSettings = base.blockSettings(0);
      require(baseSettings.has_value(), "gain controls lost the base model block");
      const auto renderGainReference = [&](float inputGain, float outputGain) {
        auto host = restoreWithGains(model, instances[0].state, inputGain, outputGain);
        std::vector<float> expected;
        for (std::size_t block = 0; block <= warmBlocks; ++block)
          expected = processBlock(*host, makeInput(0, block));
        requireSignal(expected);
        unload(host);
        return expected;
      };
      const auto expectedBase = renderGainReference(baseSettings->input, baseSettings->output);
      const auto expectedInput = renderGainReference(baseSettings->input + 0.1f,
                                                     baseSettings->output);
      const auto expectedOutput = renderGainReference(baseSettings->input,
                                                      baseSettings->output - 0.1f);
      require(peakDifference(expectedBase, expectedInput) > 1e-4f,
              "isolated input gain did not change settled audio");
      require(peakDifference(expectedBase, expectedOutput) > 1e-4f,
              "isolated output gain did not change settled audio");

      auto inputReference = restoreWithGains(model, instances[0].state, baseSettings->input,
                                             baseSettings->output);
      auto inputChanged = restoreWithGains(model, instances[0].state, baseSettings->input + 0.1f,
                                           baseSettings->output);
      auto outputChanged = restoreWithGains(model, instances[0].state, baseSettings->input,
                                            baseSettings->output - 0.1f);
      for (std::size_t block = 0; block <= warmBlocks; ++block) {
        const auto input = makeInput(0, block);
        const auto reference = processBlock(*inputReference, input);
        const auto changedInput = processBlock(*inputChanged, input);
        const auto changedOutput = processBlock(*outputChanged, input);
        if (block != warmBlocks) continue;
        compare(reference, expectedBase, "base gain probe diverged from its isolated reference");
        compare(changedInput, expectedInput,
                "input gain probe diverged from its isolated reference");
        compare(changedOutput, expectedOutput,
                "output gain probe diverged from its isolated reference");
      }
      unload(inputReference);
      unload(inputChanged);
      unload(outputChanged);
    }

    // Freeze the expected continuation before any host teardown can affect a reference.
    constexpr auto nextBlock = warmBlocks + continuationBlocks;
    for (std::size_t i = 0; i < instanceCount; ++i) {
      for (std::size_t block = 0; block < continuationBlocks; ++block) {
        const auto input = makeInput(i, nextBlock + block);
        auto expected = processBlock(*controls[i], input);
        requireSignal(expected);
        require(peakDifference(expected, processBlock(*bypass[i], input)) > 1e-4f,
                "continuation indistinguishable from NAM bypass");
        continuation[i][block] = std::move(expected);
      }
    }
    unload(instances[1].host);
    require(instances[1].model.expired(), "instance 2 retained its original model");
    for (std::size_t block = 0; block < continuationBlocks; ++block) {
      for (std::size_t i = 0; i < instanceCount; ++i) {
        if (i == 1) continue;
        require(!instances[i].model.expired(), "unloading a sibling released this model");
        const auto audio = processBlock(*instances[i].host, makeInput(i, nextBlock + block));
        requireSignal(audio);
        compare(audio, continuation[i][block], "surviving instance changed after sibling unload");
      }
    }
    std::cout << "instance 2 released its model and instances 1, 3 and 4 continued independently\n";

    for (auto& instance : instances)
      if (instance.host) unload(instance.host);
    for (auto& control : controls) unload(control);
    for (auto& dry : bypass) unload(dry);
    for (const auto& instance : instances)
      require(instance.model.expired(), "model survived complete teardown");
    for (auto& instance : instances) instance.host = restore(model, instance.state);
    for (std::size_t block = 0; block < nextBlock + continuationBlocks; ++block) {
      for (std::size_t i = 0; i < instanceCount; ++i) {
        const auto actual = processBlock(*instances[i].host, makeInput(i, block));
        if (block < warmBlocks) continue;
        const auto& expected = block < nextBlock ? settled[i][block - warmBlocks]
                                                 : continuation[i][block - nextBlock];
        compare(actual, expected, "recreated instance differs after settling");
      }
    }
    for (auto& instance : instances) unload(instance.host);
    std::cout << "all four recreated models matched the settled and continuation audio\n";
    std::cout << "TONE3000 multi-instance isolation and continuation passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
