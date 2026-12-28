#include "../src/A2ModelIdentity.hpp"
#include "../src/NamTiers.hpp"
#include "A2Fixture.hpp"

#include <cmath>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <stdexcept>

namespace {
using namespace t3k;
using Json = nlohmann::json;

void require(bool ok, const char* message) {
  if (!ok) throw std::runtime_error(message);
}

struct Breakpoints final : nam::SlimmableModel {
  std::vector<double> values;
  void SetSlimmableSize(double) override {}
  std::vector<double> GetSlimmableSizeBreakpoints() const override { return values; }
};

void verify(const Json& root, std::span<const uint8_t> original = {}) {
  const bool container = root.at("architecture") == "SlimmableContainer";
  Breakpoints limits;
  std::vector<float> sizes{0.0f, 0.5f, 1.0f};
  if (container) {
    const auto& rows = root.at("config").at("submodels");
    for (std::size_t i = 0; i + 1 < rows.size(); ++i) {
      const auto value = rows.at(i).at("max_value").get<double>();
      limits.values.push_back(value);
      if (value > 0.0 && value < 1.0) {
        const auto x = static_cast<float>(value);
        sizes.insert(sizes.end(), {std::nextafter(x, 0.f), x, std::nextafter(x, 1.f)});
      }
    }
  }
  const auto text = original.empty() ? root.dump() : std::string{};
  const auto bytes = original.empty() ? std::span(reinterpret_cast<const uint8_t*>(text.data()), text.size())
                                      : original;
  require(inspectGpuEligibility(bytes) == GpuEligibility::A2, "invalid fixture");
  NamTiers tiers(container ? &limits : nullptr, root, GpuEligibility::A2);
  for (const auto size : sizes) {
    const auto selected = tiers.a2Selection(size);
    auto actual = importA2Model(bytes, size);
    require(selected && actual && selected->index == actual->index && selected->kind == actual->kind,
            "tier and imported weights disagree");
    const auto id = a2TierId(*actual);
    if (!original.empty() && (size == 0 || size == 1)) std::cout << size << " " << id << '\n';
    actual->weights.at(0) = std::nextafter(actual->weights.at(0), std::numeric_limits<float>::infinity());
    require(id != a2TierId(*actual), "one binary32 step lost");
    if (!container) require(!tiers.at(size), "fixed standalone model acquired a selector");
  }
  for (float invalid : {-1.f, 1.1f, std::numeric_limits<float>::quiet_NaN()})
    require(!tiers.a2Selection(invalid), "invalid size accepted");
  require(!NamTiers(&limits, root, GpuEligibility::UnsupportedRate).a2Selection(0.f),
          "unsupported model acquired A2 identity");
}
} // namespace

int main(int argc, char** argv) try {
  auto root = fixtures::a2Container();
  verify(root);
  auto& rows = root.at("config").at("submodels");
  for (const auto& row : rows) verify(row.at("model"));
  // The next two thresholds coincide after conversion to float. The
  // unreachable child cannot renumber the selected sibling.
  rows.push_back(rows[0]);
  rows[0]["max_value"] = 0.3;
  rows[1]["max_value"] = std::nextafter(0.3, 1.0);
  rows[2]["max_value"] = 1.0;
  verify(root);
  rows[0]["max_value"] = 0.0;
  rows[1]["max_value"] = 0.7;
  verify(root);
  rows.erase(0);
  rows.erase(0);
  verify(root);
  require(!NamTiers{}.a2Selection(0.f), "absent selection acquired A2 identity");
  if (argc == 2) {
    std::ifstream input(argv[1], std::ios::binary);
    require(input.good(), "missing model file");
    const std::vector<uint8_t> raw(std::istreambuf_iterator<char>{input}, {});
    require(inspectGpuEligibility(raw) == GpuEligibility::A2, "invalid input model");
    verify(Json::parse(raw), raw);
  } else require(argc == 1, "expected optional A2 model filename");
  std::cout << "A2 selection and model identity passed\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
