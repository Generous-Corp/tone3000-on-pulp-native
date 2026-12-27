#include "src/Processor.hpp"

#include <pulp/audio/buffer.hpp>
#include <pulp/format/headless.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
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

void compare(const std::vector<float>& actual, const std::vector<float>& expected,
             const char* message) {
  require(actual.size() == expected.size(), message);
  float peak = 0.0f;
  for (std::size_t index = 0; index < actual.size(); ++index)
    peak = std::max(peak, std::abs(actual[index] - expected[index]));
  if (peak > 1e-6f)
    throw std::runtime_error(std::string(message) + " peak=" + std::to_string(peak));
}

HostPtr restore(const std::vector<std::uint8_t>& state) {
  auto host = std::make_unique<Host>(createTone3000);
  require(host->load_state(state), "fresh instance rejected saved state");
  host->prepare(48000, static_cast<int>(blockFrames), 2, 2);
  require(host->save_state() == state, "fresh instance changed saved state after prepare");
  return host;
}

HostPtr makeDirect(const std::filesystem::path& model, std::size_t index) {
  auto host = std::make_unique<Host>(createTone3000);
  auto& processor = static_cast<t3k::Processor&>(*host->processor());
  processor.loadModel(model);
  auto settings = processor.blockSettings(0);
  require(settings.has_value(), "direct control did not create a block");
  settings->input = 0.42f + static_cast<float>(index) * 0.04f;
  settings->output = 0.58f - static_cast<float>(index) * 0.03f;
  require(processor.setBlockSettings(0, *settings), "direct control settings failed");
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

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "Usage: " << argv[0] << " model.nam\n";
    return 2;
  }
  try {
    const std::filesystem::path model = argv[1];
    require(std::filesystem::is_regular_file(model), "model path is not a regular file");

    std::array<Instance, instanceCount> instances;
    std::array<HostPtr, instanceCount> controls;
    std::array<std::vector<float>, instanceCount> firstRestored;
    for (std::size_t i = 0; i < instanceCount; ++i) {
      auto& lane = instances[i];
      lane.host = makeDirect(model, i);
      lane.model = modelIdentity(*lane.host);
      lane.state = lane.host->save_state();
      require(!lane.state.empty(), "instance did not save state");
      controls[i] = restore(lane.state);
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
        const auto original = processBlock(*instances[i].host, input);
        auto restored = processBlock(*controls[i], input);
        if (block == 0) firstRestored[i] = restored;
        if (block >= warmBlocks) {
          compare(restored, original, "restored audio diverged from its direct source");
          require(std::any_of(original.begin(), original.end(),
                              [](float sample) { return std::abs(sample) > 1e-5f; }),
                  "silent control cannot prove state restore");
        }
      }
    }
    for (std::size_t i = 0; i < instanceCount; ++i)
      for (std::size_t j = 0; j < i; ++j)
        require(firstRestored[i] != firstRestored[j], "distinct inputs produced identical audio");
    std::cout << "four same-model instances matched their restored controls after startup\n";

    unload(instances[1].host);
    require(instances[1].model.expired(), "instance 2 retained its original model");
    for (std::size_t block = warmBlocks + continuationBlocks;
         block < warmBlocks + 2 * continuationBlocks; ++block) {
      for (std::size_t i = 0; i < instanceCount; ++i) {
        if (i == 1) continue;
        require(!instances[i].model.expired(), "unloading a sibling released this model");
        const auto input = makeInput(i, block);
        compare(processBlock(*instances[i].host, input), processBlock(*controls[i], input),
                "surviving instance changed after sibling unload");
      }
    }
    std::cout << "instance 2 released its model and instances 1, 3 and 4 continued independently\n";

    for (auto& instance : instances)
      if (instance.host) unload(instance.host);
    for (auto& control : controls) unload(control);
    for (std::size_t i = 0; i < instanceCount; ++i) {
      require(instances[i].model.expired(), "model survived complete teardown");
      instances[i].host = restore(instances[i].state);
      compare(processBlock(*instances[i].host, makeInput(i, 0)), firstRestored[i],
              "recreated instance differs from its first restored render");
    }
    for (auto& instance : instances) unload(instance.host);
    std::cout << "all four model lifetimes ended before recreation and again after replay\n";
    std::cout << "TONE3000 multi-instance isolation and continuation passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
