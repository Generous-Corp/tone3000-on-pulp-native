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
#include <string_view>
#include <utility>
#include <vector>

namespace {

constexpr std::size_t instanceCount = 4;
constexpr std::size_t blockFrames = 128;
constexpr std::size_t warmBlocks = 16;
constexpr std::size_t continuationBlocks = 4;

void require(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

using Host = pulp::format::HeadlessHost;
using HostPtr = std::unique_ptr<Host>;

struct Instance {
  HostPtr host;
  std::vector<std::uint8_t> state;
  std::vector<float> input;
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
    for (std::size_t index = 0; index < instanceCount; ++index) {
      auto host = std::make_unique<Host>(createTone3000);
      auto& processor = static_cast<t3k::Processor&>(*host->processor());
      processor.loadModel(model);
      auto settings = processor.blockSettings(0);
      require(settings.has_value(), "loaded model did not create a block");
      settings->input = 0.42f + static_cast<float>(index) * 0.04f;
      settings->output = 0.58f - static_cast<float>(index) * 0.03f;
      require(processor.setBlockSettings(0, *settings), "could not set per-instance controls");
      host->prepare(48000, static_cast<int>(blockFrames), 2, 2);
      instances[index] = {std::move(host), instances[index].state, makeInput(index, 0)};
      instances[index].state = instances[index].host->save_state();
      require(!instances[index].state.empty(), "instance did not save state");
    }

    for (std::size_t left = 0; left < instanceCount; ++left)
      for (std::size_t right = left + 1; right < instanceCount; ++right)
        require(instances[left].state != instances[right].state,
                "per-instance state unexpectedly aliased");

    std::array<HostPtr, instanceCount> controls;
    std::array<std::vector<float>, instanceCount> firstOutputs;
    for (std::size_t index = 0; index < instanceCount; ++index) {
      auto firstRestore = restore(instances[index].state);
      const auto expected = processBlock(*firstRestore, instances[index].input);
      auto secondRestore = restore(instances[index].state);
      compare(processBlock(*secondRestore, instances[index].input), expected,
              "saved state did not reproduce the restored instance output");
      controls[index] = makeDirect(model, index);
      firstOutputs[index] = expected;
    }
    for (std::size_t left = 0; left < instanceCount; ++left)
      for (std::size_t right = left + 1; right < instanceCount; ++right)
        require(firstOutputs[left] != firstOutputs[right],
                "distinct inputs did not produce distinct instance output");
    std::cout << "four same-model instances rendered distinct inputs and restored state independently\n";

    for (std::size_t block = 0; block < warmBlocks; ++block) {
      for (std::size_t index = 0; index < instanceCount; ++index) {
        const auto input = makeInput(index, block);
        const auto actual = processBlock(*instances[index].host, input);
        const auto expected = processBlock(*controls[index], input);
        if (block >= 12)
          compare(actual, expected, "warm-up output diverged before unload");
      }
    }

    instances[1].host->release();
    instances[1].host.reset();
    require(!instances[1].host, "unloaded instance remained live");

    for (std::size_t block = warmBlocks; block < warmBlocks + continuationBlocks; ++block) {
      for (std::size_t index : {std::size_t{0}, std::size_t{2}, std::size_t{3}}) {
        const auto input = makeInput(index, block);
        compare(processBlock(*instances[index].host, input),
                processBlock(*controls[index], input),
                "surviving instance changed after sibling unload");
      }
    }
    std::cout << "unloaded instance 2 while instances 1, 3 and 4 continued with isolated output\n";

    for (auto& instance : instances)
      if (instance.host) instance.host->release();
    for (auto& control : controls)
      if (control) control->release();
    std::cout << "TONE3000 multi-instance isolation and continuation passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
