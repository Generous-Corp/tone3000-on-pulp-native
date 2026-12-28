#pragma once

#include "GpuEligibility.hpp"
#include <pulp/runtime/crypto.hpp>

#include <bit>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace t3k {

// Timing records apply to a program layout. A model identity must also
// distinguish two siblings of that layout with different trained weights.
// Encode the validated topology and binary32 weights in little-endian order
// so ABI padding, native byte order and JSON number formatting are irrelevant.
inline std::string a2TierId(const A2Model& model) {
  static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);
  std::vector<uint8_t> data;
  data.reserve((model.weights.size() + 80) * 4);
  const auto append = [&](uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8)
      data.push_back(static_cast<uint8_t>(value >> shift));
  };
  append(1); // Layout version for the fixed mono NAM 0.7.0 A2 descriptor.
  append(model.kind == A2Model::Kind::Lite ? 3 : 8);
  append(model.sampleRate);
  append(model.blockSize);
  append(model.headKernel);
  append(static_cast<uint32_t>(model.kernels.size()));
  for (std::size_t i = 0; i < model.kernels.size(); ++i) {
    append(model.kernels[i]);
    append(model.dilations[i]);
    append(model.layerOffsets[i]);
  }
  append(model.headOffset);
  append(model.scaleOffset);
  append(static_cast<uint32_t>(model.weights.size()));
  for (const float weight : model.weights) append(std::bit_cast<uint32_t>(weight));
  const auto kind = model.kind == A2Model::Kind::Lite ? "tone3000-a2-lite-" : "tone3000-a2-full-";
  return kind + std::to_string(model.index) + "-" + pulp::runtime::sha256_hex(data.data(), data.size());
}

} // namespace t3k
