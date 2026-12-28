#include "../src/GpuNam.hpp"
#include "A2Fixture.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace t3k {
struct NamStageTestAccess {
#if !T3K_HAS_A2_PROVIDER_API
  // This translation unit includes GpuNam first. A provider-less SDK
  // must still compile the CPU reserve and its full receptive field.
  static_assert(A2Model::blockSize == GpuNam::blockSize);
  static_assert(GpuNam::historyBlocks == 50);
  static_assert(A2RuntimeConfig{3, 3, 3, 16}.valid());
  static_assert(!A2RuntimeConfig{3, 3, 3, 4}.valid());
#endif
  static auto delayed(std::span<const std::uint8_t> bytes, unsigned lead, unsigned tier) {
    return GpuNam::delayedCpu(bytes, lead, tier, nullptr);
  }
#if T3K_HAS_A2_PROVIDER_API
  static auto take(NamBlockTiming& timing) { return GpuNam::takeBlockTiming(timing); }
  static auto checked(GpuNam& adapter, NamBlockTiming timing, std::size_t due) {
    return adapter.checkedTiming(timing, due);
  }
#endif
};
} // namespace t3k

namespace {
using namespace t3k;
constexpr unsigned block = GpuNam::blockSize;
constexpr unsigned frames = 24 * block;
constexpr std::array<unsigned, 9> slices{1, 64, 127, 32, 129, 256, 96, 511, 13};
using Signal = std::array<NAM_SAMPLE, frames>;

void require(bool value, const char* detail) {
  if (!value) throw std::runtime_error(detail);
}

#if T3K_HAS_A2_PROVIDER_API
NamBlockTiming makeTiming(std::uint64_t stamp, std::uint32_t blocksAfter) {
  NamBlockTiming timing{};
  timing.callback_start_ns = stamp;
  timing.min_callback_gap_ns = 10'000;
  timing.blocks_after = blocksAfter;
  timing.max_blocks_per_callback = 2;
  return timing;
}

void checkA2TimingCountdown() {
  const auto bytes = fixtures::a2SignalBytes();
  constexpr std::uint64_t stamp = 1'000'000;

  auto twoBlocks = NamStageTestAccess::delayed(bytes, 2, 0);
  require(twoBlocks != nullptr, "could not create timing probe");
  auto cursor = NamStageTestAccess::checked(*twoBlocks, makeTiming(stamp, 1), 2);
  const auto first = NamStageTestAccess::take(cursor);
  const auto second = NamStageTestAccess::take(cursor);
  require(first.callback_start_ns == stamp && first.blocks_after == 1,
          "first due block changed the supplied countdown");
  require(second.callback_start_ns == stamp && second.blocks_after == 0 && cursor.blocks_after == 0,
          "second due block did not consume the countdown");
  require(!NamStageTestAccess::checked(*twoBlocks, makeTiming(stamp, 0), 1).callback_start_ns,
          "a spent timestamp was reused after two blocks");

  auto split = NamStageTestAccess::delayed(bytes, 2, 0);
  require(split != nullptr, "could not create split timing probe");
  const auto splitFirst = NamStageTestAccess::checked(*split, makeTiming(stamp, 1), 1);
  const auto splitSecond = NamStageTestAccess::checked(*split, makeTiming(stamp, 0), 1);
  require(splitFirst.callback_start_ns == stamp && splitFirst.blocks_after == 1 &&
              splitSecond.callback_start_ns == stamp && splitSecond.blocks_after == 0,
          "split submissions did not preserve the countdown");

  auto invalid = NamStageTestAccess::delayed(bytes, 2, 0);
  require(invalid != nullptr, "could not create invalid-stamp probe");
  require(NamStageTestAccess::checked(*invalid, makeTiming(stamp, 1), 1).callback_start_ns == stamp,
          "valid timing probe was rejected");
  const auto noDeadline = NamStageTestAccess::checked(*invalid, makeTiming(0, 0), 1);
  require(!noDeadline.callback_start_ns && !noDeadline.blocks_after,
          "invalid callback stamp acquired a submission deadline");
}
#endif

struct Lane {
  std::unique_ptr<GpuNam> adapter;
  GpuRigProtection protection;
  Signal input{}, output{}, expected{};
};

void checkReserve(unsigned lead) {
  const auto bytes = fixtures::a2SignalBytes();
  const auto document = nlohmann::json::parse(bytes.begin(), bytes.end());
  const auto delay = (lead + 1) * block;
  std::array<Lane, 4> lanes{};
  for (unsigned i = 0; i < lanes.size(); ++i) {
    auto& lane = lanes[i];
    const auto tier = i % 2;
    lane.adapter = NamStageTestAccess::delayed(bytes, lead, tier);
    require(lane.adapter && lane.adapter->latencySamples() == static_cast<int>(delay),
            "incorrect delayed CPU latency");
    // Compare with an isolated rendering of the chosen child, without the adapter.
    auto direct = nam::get_dsp(document.at("config").at("submodels").at(tier).at("model"));
    direct->ResetAndPrewarm(48000, block);
    for (unsigned j = 0; j < frames; ++j)
      lane.input[j] = static_cast<float>(0.2 * std::cos((i + 1) * (j + 13) * .011));
    for (unsigned j = 0; j + delay < frames; j += block) {
      NAM_SAMPLE* in[]{lane.input.data() + j};
      NAM_SAMPLE* out[]{lane.expected.data() + j + delay};
      direct->process(in, out, block);
    }
  }

  for (unsigned start = 0, turn = 0; start < frames; ++turn) {
    const auto count = std::min(slices[turn % slices.size()], frames - start);
    for (auto& lane : lanes) {
      auto& path = *lane.adapter;
      require(path.startupPadding() == (start < delay ? delay - start : 0), "padding drift");
      require(path.blocksDue(count) == ((start % block) + count) / block, "wrong block count");
      path.processBlock(lane.input.data() + start, lane.output.data() + start, count, lane.protection);
      for (unsigned j = start; j < start + count; ++j) {
        const auto dry = path.delayDry(static_cast<float>(lane.input[j]));
        require(dry == (j < delay ? 0.f : lane.input[j - delay]), "dry compensation drift");
        if (j < delay) require(lane.output[j] == 0, "unexpected wet startup signal");
      }
    }
    start += count;
  }
  for (const auto& lane : lanes) {
    double peak = 0;
    for (unsigned j = 0; j < frames; ++j) {
      require(std::abs(lane.output[j] - lane.expected[j]) < 1e-6, "reserve signal or tier changed");
      peak = std::max(peak, std::abs(static_cast<double>(lane.output[j])));
    }
    require(peak > 1e-3, "silent reserve control");
    const auto delivery = lane.adapter->delivery();
    require(!delivery.gpu_blocks && !delivery.cpu_fallback_blocks && !lane.protection.dropouts &&
                !lane.protection.protectedCpuBlocks, "reserve invented transport activity or a dropout");
  }
}
} // namespace

int main() try {
  static_assert(A2RuntimeConfig{3, 3, 3, 8}.valid());
  static_assert(!A2RuntimeConfig{3, 1, 1, 8}.valid());
  static_assert(!A2RuntimeConfig{3, 65, 3, 8}.valid());
  static_assert(!A2RuntimeConfig{3, 3, 3, 5}.valid());
#if T3K_HAS_A2_PROVIDER_API
  checkA2TimingCountdown();
  std::cout << "Two due blocks counted down 1 to 0, split, duplicate and invalid stamps checked\n";
#endif
  checkReserve(2);
  checkReserve(3);
  checkReserve(5);
  std::cout << "Four independent CPU reserves matched their tier, dry and wet delay at 384, 512 and 768 samples\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
