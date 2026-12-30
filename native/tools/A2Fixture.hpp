#pragma once

#include <json.hpp>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace t3k::fixtures {
using Json = nlohmann::json;

// A small two-layer WaveNet. The SDK checks the weight count, so grow the
// list until the caller's check accepts it.
template <class Accepts>
std::vector<std::uint8_t> a1Bytes(Accepts accepts) {
  Json layer = {{"input_size", 1}, {"condition_size", 1}, {"channels", 2}, {"kernel_size", 3},
                {"head_size", 1}, {"head_bias", false}, {"activation", "Tanh"}, {"gated", false},
                {"dilations", {1, 64, 512, 130}}};
  auto second = layer;
  second["dilations"] = {2, 300};
  second["head_bias"] = true;
  second["head_size"] = 1;
  layer["head_size"] = 2;
  second["input_size"] = 2;
  Json model = {{"version", "0.5.4"}, {"architecture", "WaveNet"}, {"sample_rate", 48000},
                {"config", {{"layers", {layer, second}}, {"head", nullptr}, {"head_scale", 1.0}}}};
  Json weights = Json::array();
  std::vector<std::uint8_t> bytes;
  std::uint32_t seed = 1;
  do {
    seed = seed * 1664525u + 1013904223u;
    weights.push_back(0.9f * (static_cast<float>(seed >> 8) / 8388608.0f - 1.0f));
    model["weights"] = weights;
    model["weights"].push_back(1.0f);
    const auto text = model.dump();
    bytes.assign(text.begin(), text.end());
    if (weights.size() >= 1000) throw std::runtime_error("no weight count was accepted");
  } while (!accepts(bytes));
  return bytes;
}

inline Json a2WaveNet(int channels) {
  Json layer = {
      {"input_size", 1}, {"condition_size", 1}, {"channels", channels}, {"bottleneck", channels},
      {"groups_input", 1}, {"groups_input_mixin", 1},
      {"kernel_sizes", {6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 15, 15, 6, 6, 6, 6, 6, 6, 6}},
      {"dilations", {1, 3, 7, 17, 41, 101, 239, 1, 3, 7, 17, 41, 101, 239, 1, 13, 1, 3, 7, 17, 41, 101, 239}},
      {"activation", Json(23, Json{{"type", "LeakyReLU"}, {"negative_slope", 0.01}})},
      {"gating_mode", Json(23, "none")}, {"secondary_activation", Json(23, nullptr)},
      {"layer1x1", {{"active", true}, {"groups", 1}}},
      {"head1x1", {{"active", false}, {"out_channels", channels}, {"groups", 1}}},
      {"head", {{"out_channels", 1}, {"kernel_size", 16}, {"head_dilation", 1}, {"bias", true}}},
      {"conv_pre_film", false}, {"activation_post_film", {{"active", false}, {"shift", true}}},
      {"slimmable", nullptr}};
  std::vector<float> weights(channels == 3 ? 1871 : 12146);
  for (std::size_t i = 0; i < weights.size(); ++i)
    weights[i] = (channels == 3 ? -1.0f : 1.0f) * (i + 1) / 16384.0f;
  return {{"architecture", "WaveNet"}, {"version", "0.7.0"}, {"sample_rate", 48000.0},
          {"metadata", {{"loudness", -18.5}, {"input_level_dbu", nullptr}}},
          {"config", {{"in_channels", 1}, {"out_channels", 1}, {"head_scale", 0.02},
                      {"condition_dsp", nullptr}, {"head", nullptr}, {"layers", Json::array({layer})}}},
          {"weights", weights}};
}

inline Json a2Container() {
  return {{"architecture", "SlimmableContainer"}, {"version", "0.7.0"}, {"sample_rate", 48000},
          {"metadata", {{"output_level_dbu", 3.0}}}, {"weights", Json::array()},
          {"config", {{"submodels", Json::array({{{"max_value", 0.375}, {"model", a2WaveNet(3)}},
                                                 {{"max_value", 1.0}, {"model", a2WaveNet(8)}}})}}}};
}

// Keep one small, signal-bearing fixture for processor restore and independent
// instance tests. It is generated in memory and must never be distributed as a
// model asset or treated as a release receipt.
inline std::vector<std::uint8_t> a2SignalBytes(float delayedTap = 0.25f,
                                               float headTap = 1.0f,
                                               float headScale = 1.0f) {
  auto root = a2Container();
  for (auto& entry : root["config"]["submodels"]) {
    auto& model = entry["model"];
    const auto channels = model["config"]["layers"][0]["channels"].get<std::size_t>();
    std::vector<float> weights(model["weights"].size());
    // Seed the first rechannel lane so the delayed convolution tap is
    // observable independently of the head-history tap.
    weights.at(0) = 1.0f;
    // Keep a delayed first-layer tap active so an instance's prior callback
    // history is observable.  The multi-instance test relies on this to
    // detect accidental history sharing between sibling processors.
    // The stream starts with the C-value rechannel matrix, so layer-0
    // convolution weights begin at offset C (3 for Lite, 8 for Full).
    weights.at(channels + 0 * channels * channels + 0 * channels + 0) = delayedTap;
    weights.at(2 * channels + 6 * channels * channels) = channels == 3 ? 0.5f : 1.0f;
    weights.at(weights.size() - 2 - 16 * channels + 15) = headTap;
    weights.back() = headScale;
    model["weights"] = std::move(weights);
  }
  const auto text = root.dump();
  return {text.begin(), text.end()};
}

// Every layer carries signal, so a reserve that starts cold differs audibly
// for many blocks. The model above settles within its first one.
inline std::vector<std::uint8_t> a2HistoryBytes(float spread = 0.5f) {
  auto root = a2Container();
  for (auto& entry : root["config"]["submodels"]) {
    auto& model = entry["model"];
    std::vector<float> weights(model["weights"].size());
    std::uint32_t seed = 7;
    for (auto& weight : weights) {
      seed = seed * 1664525u + 1013904223u;
      weight = spread * (static_cast<float>(seed >> 8) / 8388608.0f - 1.0f);
    }
    weights.back() = 0.02f;
    model["weights"] = std::move(weights);
  }
  const auto text = root.dump();
  return {text.begin(), text.end()};
}

} // namespace t3k::fixtures
