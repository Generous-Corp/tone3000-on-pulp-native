#include "../src/GpuEligibility.hpp"
#include "A2Fixture.hpp"

#if __has_include(<pulp/gpu_audio/gpu_neural_model.hpp>) && __has_include(<pulp/gpu_audio/gpu_audio_transport.hpp>) && \
    __has_include(<pulp/gpu_audio/gpu_audio_capability.hpp>)
#include <pulp/gpu_audio/gpu_audio_transport.hpp>
#include <pulp/gpu_audio/gpu_neural_model.hpp>
#define T3K_TEST_A1_TRANSPORT 1
#endif

#include <algorithm>
#include <iostream>
#include <iterator>
#include <limits>
#include <string>
#include <utility>

namespace {
using t3k::A2Model;
using t3k::GpuEligibility;
using Json = nlohmann::json;

int cases = 0, failures = 0;

void check(bool passed, std::string_view name) {
  ++cases;
  if (!passed) {
    ++failures;
    std::cerr << "Failed: " << name << '\n';
  }
}

void testA1GpuAdmission() {
  check(t3k::a1GpuRefusal({"MacBookPro18,4", "26C62"}) == t3k::a1GpuSafetyReason,
        "A1 safety profile must explain the CPU fallback");
  check(t3k::a1GpuRefusal({"MacBookPro18,3", "26C62"}).empty(),
        "A1 safety profile is machine-specific");
  check(t3k::a1GpuRefusal({"MacBookPro18,4", "26C63"}).empty(),
        "A1 safety profile is OS-build-specific");
}

std::span<const uint8_t> bytes(std::string_view text) {
  return {reinterpret_cast<const uint8_t*>(text.data()), text.size()};
}

constexpr std::string_view a1Fixture = R"({"architecture":"WaveNet","version":"0.5.1","config":{"layers":[{"input_size":1,"condition_size":1,"channels":1,"kernel_size":1,"head_size":1,"head_bias":false,"activation":"Tanh","dilations":[1]}]},"weights":[0,0,0,0,0,0,0,1]})";
[[maybe_unused]] constexpr auto a1Digest = "8609e98a0581db8e862a8fc79791ee6931905ce8dfe5a094e6fb9e64d0b05ac5";

// Observe the arguments from acceptsGpuWaveNet. The SDK echoes latency and
// fallback, so calling it directly with 384 would miss a stale product request.
template <class Descriptor>
struct A1Probe {
  const Descriptor& descriptor;
  friend auto evaluate_gpu_wavenet_eligibility(const A1Probe& probe, int latency, bool fallback) {
    const auto result = evaluate_gpu_wavenet_eligibility(probe.descriptor, latency, fallback);
    check(result.accepted() && result.latency_samples == 384 && result.cpu_fallback_available,
          "A1 evaluator reports 384 samples with CPU fallback");
    return result;
  }
};

// Only --a1-provider acquires a device. Preparation alone can succeed on CPU.
void testA1(const auto& model, bool requireProvider) {
  const auto descriptor = model.descriptor();
  if constexpr (requires {
    evaluate_gpu_wavenet_eligibility(descriptor, 384, true).latency_samples;
    evaluate_gpu_wavenet_eligibility(descriptor, 384, true).cpu_fallback_available;
  }) {
    check(model.eligibility == GpuEligibility::Eligible && descriptor.block_size == 128 &&
              descriptor.sample_rate == 48000 && descriptor.stream_instances == 1 &&
              t3k::acceptsGpuWaveNet(A1Probe{descriptor}),
          "single-stream A1 at 48 kHz with a 128-sample quantum");
    auto wrongRate = descriptor;
    wrongRate.sample_rate = 44100;
    check(!t3k::acceptsGpuWaveNet(wrongRate), "A1 evaluator rejects a 44.1 kHz descriptor");
    if (!requireProvider || failures) return;

#ifdef T3K_TEST_A1_TRANSPORT
    using namespace pulp::gpu_audio;
    // The eight-weight fixture has a silent output for every input.
    int state = 0;
    const GpuNeuralCpuKernel cpu{
        .state = &state, .prepare = [](void*) noexcept { return true; },
        .process = [](void*, const float*, float* out, uint32_t n) noexcept { std::fill_n(out, n, 0.f); },
        .reset = [](void*) noexcept {}};
    const GpuWaveNetSession::Config session{
        .descriptor = descriptor, .weights = model.weights, .slots = 16,
        .completion_policy = GpuWaveNetCompletionPolicy::TimedWaitAny, .completion_wait_ns = 250'000};
    auto result = make_gpu_neural_model({
        .family = NeuralFamily::WaveNet,
        .manifest = {.model_id = "test-a1", .architecture = "nam.wavenet", .model_version = "0.5",
                     .artifact_id = a1Digest, .artifact_sha256 = a1Digest, .license = "NAM", .runtime = "nam",
                     .artifact_size_bytes = a1Fixture.size(), .sample_rate_hz = 48000, .local_research = true},
        .block_size = descriptor.block_size, .channel_kernels = {&cpu, 1},
        .wavenet_gpu = &session, .gpu_max_inflight = 4});
    if (!result) return check(false, "A1 neural model creation");
    GpuNeuralRealtimeNode node(GpuNeuralRealtimeNode::Config{
        .family = NeuralFamily::WaveNet, .model = std::move(result.model),
        .lead_blocks = 2, .capacity = 16, .max_inflight = 4,
        .completion_service_wait_ns = 250'000, .miss_policy = MissPolicy::CpuFallback});
    if (!node.prepare() || !node.gpu_kernel_available() || !node.cpu_fallback_prepared())
      return check(false, "A1 requires a GPU kernel and prepared CPU shadow");
    GpuAudioTransport transport;
    if (!transport.prepare(&node, {.ring_blocks = 16, .run_worker_thread = false}))
      return check(false, "A1 transport preparation");
    const auto report = transport.capability_report();
    check(report.prepared && report.eligibility == GpuAudioEligibility::Eligible &&
              report.path == GpuAudioExecutionPath::SharedMemory &&
              (report.provider == GpuAudioProvider::Dawn || report.provider == GpuAudioProvider::Metal) &&
              report.fallback_policy == MissPolicy::CpuFallback && report.fallback_available,
          "A1 transport identifies a GPU provider with CPU fallback");
    check(report.prepared_lead_blocks == 2 && transport.latency_samples() == 256 &&
              transport.latency_samples() + descriptor.block_size == 384,
          "A1 transport plus one adapter block totals 384 samples");
#else
    check(false, "A1 provider requires the neural transport API");
#endif
  } else if (requireProvider) {
    check(false, "A1 provider requires the WaveNet evaluator");
  }
}

void testPair(const Json& root, std::string_view text, double boundary) {
  constexpr A2Model::Layers lite{3, 75, 147, 219, 291, 363, 435, 507, 579, 651, 723, 795, 867,
                                939, 1011, 1164, 1317, 1389, 1461, 1533, 1605, 1677, 1749};
  constexpr A2Model::Layers full{8, 480, 952, 1424, 1896, 2368, 2840, 3312, 3784, 4256, 4728, 5200,
                                5672, 6144, 6616, 7664, 8712, 9184, 9656, 10128, 10600, 11072, 11544};
  const auto a1 = t3k::describeGpuModel(bytes(text));
  check(a1.eligibility == GpuEligibility::A2 && a1.layers.empty() && a1.weights.empty() &&
        !t3k::gpuEligibilityText(a1.eligibility).empty(), "A2 stays CPU-only");
  const auto select = [&](double size, std::size_t index, const char* name) {
    const auto model = t3k::importA2Model(bytes(text), size);
    const auto& source = root.at("config").at("submodels").at(index).at("model");
    const auto& layer = source.at("config").at("layers").at(0);
    check(model && model->index == index && model->kind == (index ? A2Model::Kind::Full : A2Model::Kind::Lite) &&
          model->sampleRate == 48000 && model->blockSize == 128 &&
          model->kernels == layer.at("kernel_sizes").get<A2Model::Layers>() &&
          model->dilations == layer.at("dilations").get<A2Model::Layers>() &&
          model->layerOffsets == (index ? full : lite) && model->headOffset == (index ? 12016 : 1821) &&
          model->scaleOffset == (index ? 12145 : 1870) &&
          model->weights == source.at("weights").get<std::vector<float>>(), name);
  };
  select(0.0, 0, "Lite at minimum");
  select(std::nextafter(boundary, 0.0), 0, "Lite immediately below threshold");
  select(boundary, 1, "Full at threshold");
  select(std::nextafter(boundary, 1.0), 1, "Full immediately above threshold");
  select(1.0, 1, "Full at last threshold");
  for (double size : {-0.01, 1.01, std::numeric_limits<double>::quiet_NaN(),
                      std::numeric_limits<double>::infinity()})
    check(!t3k::importA2Model(bytes(text), size), "invalid model size");

}

void testSelection(const Json& root) {
  testPair(root, root.dump(), 0.375);
  auto extended = root;
  auto& entries = extended["config"]["submodels"];
  entries[1]["max_value"] = 0.75;
  auto last = entries[0];
  last["max_value"] = 1.01;
  last["model"]["weights"][0] = -0.125;
  entries.push_back(last);
  const auto extra = extended.dump();
  const auto middle = t3k::importA2Model(bytes(extra), 0.5);
  const auto end = t3k::importA2Model(bytes(extra), 0.75);
  check(middle && middle->index == 1 && end && end->index == 2 && end->kind == A2Model::Kind::Lite &&
        end->weights.front() == -0.125f, "first strict upper bound with three complete children");

  for (double limit : {-1.0, 0.0, 1.0, 1.25}) {
    auto outside = root;
    auto& models = outside["config"]["submodels"];
    models[0]["max_value"] = limit;
    models[1]["max_value"] = 1.5;
    const auto serialized = outside.dump();
    for (double size : {0.0, 1.0}) {
      const auto selected = t3k::importA2Model(bytes(serialized), size);
      check(t3k::inspectGpuEligibility(bytes(serialized)) == GpuEligibility::A2 &&
            selected && selected->index == (size < limit ? 0u : 1u), "NAM domain endpoint");
    }
  }

  auto single = root;
  auto& tiers = single["config"]["submodels"];
  tiers.erase(0);
  auto& config = tiers[0]["model"]["config"];
  config.erase("head");
  config.erase("in_channels");
  config.erase("out_channels");
  for (const char* key : {"head1x1", "gating_mode", "secondary_activation", "slimmable",
                          "groups_input", "groups_input_mixin"})
    config["layers"][0].erase(key);
  const auto only = t3k::importA2Model(bytes(single.dump()), 0);
  check(only && only->kind == A2Model::Kind::Full && only->index == 0, "single tier with NAM defaults");
}

void testStandaloneA2(const Json& root) {
  const auto pair = root.dump();
  for (const auto size : {0.0, 1.0}) {
    const auto tier = t3k::importA2Model(bytes(pair), size);
    const auto& model = root.at("config").at("submodels").at(size == 0 ? 0 : 1).at("model");
    const auto text = model.dump();
    const auto description = t3k::describeGpuModel(bytes(text));
    check(description.eligibility == GpuEligibility::A2 && description.layers.empty() &&
              description.weights.empty() && description.dilations.empty() &&
              t3k::gpuEligibilityText(description.eligibility) == "A2 models use CPU audio",
          "standalone A2 stays on CPU without an A1 descriptor");
    for (double requested : {0.0, 0.5, 1.0}) {
      const auto only = t3k::importA2Model(bytes(text), requested);
      check(only && tier && only->index == 0 && only->kind == tier->kind &&
                only->layerOffsets == tier->layerOffsets && only->headOffset == tier->headOffset &&
                only->scaleOffset == tier->scaleOffset && only->weights == tier->weights,
            "standalone A2 preserves its tier's exact weight stream for every model size");
    }
    check(!t3k::importA2Model(bytes(text), std::numeric_limits<double>::quiet_NaN()) &&
              !t3k::importA2Model(bytes(text), 1.5),
          "standalone A2 rejects invalid model size");
    const auto reject = [&](const char* path, Json value, GpuEligibility reason = GpuEligibility::UnsupportedShape) {
      auto bad = model;
      bad[Json::json_pointer(path)] = std::move(value);
      const auto raw = bad.dump();
      check(t3k::inspectGpuEligibility(bytes(raw)) == reason && !t3k::importA2Model(bytes(raw), size), path);
    };
    reject("/version", "0.7.0junk", GpuEligibility::NonWaveNet);
    reject("/architecture", "LSTM", GpuEligibility::NonWaveNet);
    reject("/sample_rate", 44100, GpuEligibility::UnsupportedRate);
    reject("/sample_rate", 96000, GpuEligibility::UnsupportedRate);
    reject("/config/condition_dsp", Json::object());
    reject("/config/layers/0/kernel_sizes/0", 5);
    reject("/config/layers/0/dilations/1", 7);
    reject("/weights/0", 1e100);
    reject("/weights", Json::array());
    reject("/metadata/loudness", true);
    const auto trailing = text + std::string("\0garbage", 8);
    check(t3k::inspectGpuEligibility(bytes(trailing)) == GpuEligibility::UnsupportedShape &&
              !t3k::importA2Model(bytes(trailing), size),
          "standalone A2 rejects trailing bytes after a raw NUL");
  }
}

void testRateAndSerializedImportDiagnostics(const Json& root) {
  const auto original = root.dump();
  const auto originalBytes = bytes(original);
  const auto originalDescription = t3k::describeGpuModel(originalBytes);
  check(originalDescription.eligibility == GpuEligibility::A2 &&
            originalDescription.layers.empty() && originalDescription.weights.empty(),
        "A2 remains CPU-only without a GPU descriptor");
  const auto originalModel = t3k::importA2Model(originalBytes, 0.5);
  check(originalModel && originalModel->kind == A2Model::Kind::Full &&
            originalModel->sampleRate == 48000 && originalModel->blockSize == 128,
        "A2 CPU import retains its 48 kHz model contract");

  for (const auto rate : {44100, 48000, 96000}) {
    auto candidate = root;
    candidate["sample_rate"] = rate;
    const auto serialized = candidate.dump();
    const auto description = t3k::describeGpuModel(bytes(serialized));
    const auto expected = rate == 48000 ? GpuEligibility::A2 : GpuEligibility::UnsupportedRate;
    check(description.eligibility == expected && description.layers.empty() &&
              description.weights.empty(),
          "A2 parser rate classification is stable at 44.1/48/96 kHz");
    check((rate == 48000) == static_cast<bool>(t3k::importA2Model(bytes(serialized), 0.5)),
          "A2 parser import follows the rate classification");
  }

  for (const auto rate : {44100, 96000}) {
    for (std::size_t child = 0; child < root["config"]["submodels"].size(); ++child) {
      auto candidate = root;
      candidate["config"]["submodels"][child]["model"]["sample_rate"] = rate;
      const auto serialized = candidate.dump();
      check(t3k::describeGpuModel(bytes(serialized)).eligibility == GpuEligibility::UnsupportedRate &&
                !t3k::importA2Model(bytes(serialized), child == 0 ? 0.25 : 0.75),
            "Nested A2 parser child rate is rejected consistently");
    }
  }

  // A save/load-style JSON round trip must not change the selected tier or
  // offsets. This is a parser/import diagnostic. It does not exercise a host
  // or a processor save_state/load_state restore.
  auto restored = Json::parse(original);
  const auto restoredText = restored.dump();
  const auto restoredModel = t3k::importA2Model(bytes(restoredText), 0.5);
  check(restoredModel && originalModel && restoredModel->kind == originalModel->kind &&
            restoredModel->index == originalModel->index &&
            restoredModel->layerOffsets == originalModel->layerOffsets &&
            restoredModel->headOffset == originalModel->headOffset &&
            restoredModel->scaleOffset == originalModel->scaleOffset &&
            restoredModel->weights == originalModel->weights,
        "A2 parser import and selected model survive a JSON round trip");
}

void testRejections(const Json& root) {
  const auto reject = [](const Json& bad, std::string_view name,
                         GpuEligibility expected = GpuEligibility::UnsupportedShape) {
    const auto text = bad.dump();
    check(t3k::inspectGpuEligibility(bytes(text)) == expected &&
          !t3k::importA2Model(bytes(text), 0) && !t3k::importA2Model(bytes(text), 1), name);
  };
  const auto change = [&](std::string path, Json value, GpuEligibility expected = GpuEligibility::UnsupportedShape) {
    auto bad = root;
    bad[Json::json_pointer(path)] = std::move(value);
    reject(bad, path, expected);
  };
  const std::string first = "/config/submodels/0/model";
  const std::string second = "/config/submodels/1/model";
  const auto config = first + "/config";
  const auto layer = config + "/layers/0";

  change("/config/submodels", Json::array());
  change("/config/submodels", Json::object());
  change("/config/submodels/0", nullptr);
  change("/config/submodels/1/model", Json::object());
  change("/version", "0.7.0junk");
  change("/metadata", "invalid");
  change("/metadata/loudness", false);
  change("/weights", {1});
  change("/weights", nullptr);
  change("/config/in_channels", 2);
  change("/sample_rate", 44100, GpuEligibility::UnsupportedRate);
  change(second + "/sample_rate", 96000, GpuEligibility::UnsupportedRate);
  change(first + "/sample_rate", "48000", GpuEligibility::UnsupportedRate);
  change(first + "/version", "0.8.0");
  change(second + "/architecture", "LSTM");
  change(first + "/metadata/input_level_dbu", "0");
  change(second + "/metadata/output_level_dbu", 1e100);
  for (const auto& bad : Json::array({1, 2, false, "0.375", nullptr}))
    change("/config/submodels/0/max_value", bad);
  for (double bad : {0.25, 0.375, 0.99}) change("/config/submodels/1/max_value", bad);

  change(config + "/head_scale", true);
  change(config + "/head_scale", 1e100);
  change(config + "/head", Json::object());
  change(config + "/condition_dsp", Json::object());
  change(config + "/in_channels", 1.5);
  change(config + "/out_channels", 2);
  change(config + "/layers", Json::array());
  change(config + "/layers/1", Json::object());
  change(layer + "/channels", 4);
  change(layer + "/channels", 3.5);
  change(layer + "/bottleneck", 8);
  change(layer + "/condition_size", 2);
  change(layer + "/input_size", 2);
  change(layer + "/kernel_sizes/14", 6);
  change(layer + "/kernel_sizes/0", 4294967302ULL);
  change(layer + "/kernel_size", 6);
  change(layer + "/dilations/15", 1);
  change(layer + "/dilations/22", 239.0);
  change(layer + "/activation/22/type", "Tanh");
  change(layer + "/activation/0/negative_slope", 0.02);
  change(layer + "/gating_mode/15", "gated");
  change(layer + "/gated", true);
  change(layer + "/gated", 0);
  change(layer + "/secondary_activation/1", "Sigmoid");
  change(layer + "/head1x1/active", true);
  change(layer + "/head1x1", "inactive");
  change(layer + "/head1x1/out_channels", "3");
  change(layer + "/layer1x1/active", false);
  change(layer + "/layer1x1/active", 1);
  change(layer + "/layer1x1/groups", 3);
  change(layer + "/head/bias", false);
  change(layer + "/head/kernel_size", 1);
  change(layer + "/head/head_dilation", 2);
  change(layer + "/head/out_channels", 2);
  change(layer + "/conv_pre_film", true);
  change(layer + "/activation_post_film/shift", "false");
  change(layer + "/conv_post_film", Json::object());
  change(layer + "/head1x1_post_film", {{"active", true}});
  change(layer + "/groups_input", 3);
  change(layer + "/groups_input_mixin", 3);
  change(layer + "/slimmable", Json::object());
  change(layer + "/unknown_feature", true);
  change(first + "/weights/0", true);
  change(first + "/weights/1821", "0.5");
  change(first + "/weights/1870", 1e100);
  change(second + "/weights/12145", nullptr);
  change(second + "/weights/12146", 0);
  // nlohmann serializes NaN and infinity as null. Exercise raw numeric
  // overflow and invalid tokens as well as finite doubles outside float range.
  auto overflow = root;
  overflow.at(Json::json_pointer(second + "/weights/0")) = "overflow";
  for (const char* token : {"1e999", "NaN", "-Infinity"}) {
    auto text = overflow.dump();
    text.replace(text.find("\"overflow\""), 10, token);
    check(!t3k::importA2Model(bytes(text), 0) &&
          t3k::inspectGpuEligibility(bytes(text)) == GpuEligibility::UnsupportedShape, token);
  }
  const auto trailing = root.dump() + std::string("\0garbage", 8);
  check(t3k::inspectGpuEligibility(bytes(trailing)) == GpuEligibility::UnsupportedShape &&
        !t3k::importA2Model(bytes(trailing), 0) && !t3k::importA2Model(bytes(trailing), 1), "raw NUL before trailing bytes");
  for (const auto& path : {"/weights", "/version", "/sample_rate", "/config/submodels/0/max_value",
                           "/config/submodels/1/model/version", "/config/submodels/1/model/sample_rate",
                           "/config/submodels/0/model/config/head_scale", "/config/submodels/1/model/weights"}) {
    auto bad = root;
    const Json::json_pointer key(path);
    bad.at(key.parent_pointer()).erase(key.back());
    reject(bad, path);
  }
  for (const auto& path : {first + "/weights", second + "/weights", layer + "/kernel_sizes",
                           layer + "/dilations", layer + "/activation", layer + "/gating_mode",
                           layer + "/secondary_activation"}) {
    auto bad = root;
    bad.at(Json::json_pointer(path)).erase(0);
    reject(bad, path);
  }
}
} // namespace

int main(int argc, char** argv) {
  testA1GpuAdmission();
  const bool requireProvider = argc == 2 && std::string_view(argv[1]) == "--a1-provider";
  // Accept local Lite/Full pairs over stdin without redistributing capture weights.
  if (argc != 1 && !requireProvider) {
    if (argc != 2 || std::string_view(argv[1]) != "--a2-pair") return 2;
    const std::string raw{std::istreambuf_iterator<char>(std::cin), std::istreambuf_iterator<char>()};
    try {
      const auto root = Json::parse(raw);
      const auto& models = root.at("config").at("submodels");
      if (models.size() != 2 || models.at(0).at("max_value") != 0.5 ||
          models.at(1).at("max_value") != 1.0) return 2;
      testPair(root, raw, 0.5);
      testStandaloneA2(root);
      check(root.at("sample_rate") == A2Model::sampleRate,
            "real A2 fixture parser host-rate classification is 48 kHz");
      const auto restoredText = Json::parse(raw).dump();
      const auto restored = t3k::importA2Model(bytes(restoredText), 0.5);
      check(restored && restored->kind == A2Model::Kind::Full && restored->index == 1,
            "real A2 fixture parser import survives a JSON round trip");
    } catch (const Json::exception&) {
      return 2;
    }
    std::cout << "A2 parser/import diagnostics: " << cases - failures << '/' << cases
              << " checks passed; processor save_state/load_state restore is external.\n";
    return failures ? 1 : 0;
  }
  const auto eligibility = [](std::string_view json, GpuEligibility expected, const char* name) {
    check(t3k::inspectGpuEligibility(bytes(json)) == expected && !t3k::importA2Model(bytes(json), 0), name);
  };
  const std::string a1(a1Fixture);
  testA1(t3k::describeGpuModel(bytes(a1)), requireProvider);
  if (requireProvider) {
    if (!failures) std::cout << "A1 provider prepared: 256 transport + 128 adapter = 384 samples\n";
    return failures ? 1 : 0;
  }
  auto malformed = Json::parse(a1);
  malformed["weights"].erase(0);
  auto wrongRate = Json::parse(a1);
  wrongRate["sample_rate"] = 44100;
  auto gated = Json::parse(a1);
  gated["config"]["layers"][0]["gated"] = true;
  eligibility({}, GpuEligibility::Empty, "empty");
  eligibility(a1, GpuEligibility::Eligible, "valid A1");
  eligibility(malformed.dump(), GpuEligibility::UnsupportedShape, "short A1");
  eligibility(gated.dump(), GpuEligibility::UnsupportedShape, "gated A1");
  eligibility(wrongRate.dump(), GpuEligibility::UnsupportedRate, "wrong A1 rate");
  auto conditioned = Json::parse(a1);
  conditioned["sample_rate"] = 48000.0;
  conditioned["config"]["head_scale"] = 1.0;
  conditioned["config"]["condition_dsp"] = nullptr;
  eligibility(conditioned.dump(), GpuEligibility::Eligible, "A1 with null conditioning");
  conditioned["config"]["condition_dsp"] = {
      {"architecture", "Linear"}, {"version", "0.5.0"}, {"sample_rate", 48000},
      {"config", {{"receptive_field", 1}, {"bias", false}}}, {"weights", {0.0}}};
  eligibility(conditioned.dump(), GpuEligibility::UnsupportedShape, "A1 with a condition DSP");
  auto objectLayers = Json::parse(a1);
  objectLayers["config"]["layers"] = Json{{"first", objectLayers["config"]["layers"][0]}};
  eligibility(objectLayers.dump(), GpuEligibility::UnsupportedShape, "object-shaped A1 layers");
  // Each dimension below would turn into 1 if converted before validation.
  for (const char* path : {"/config/in_channels", "/config/out_channels",
                           "/config/layers/0/input_size", "/config/layers/0/condition_size",
                           "/config/layers/0/channels", "/config/layers/0/kernel_size",
                           "/config/layers/0/head_size", "/config/layers/0/dilations/0"}) {
    for (const auto& value : Json::array({1.5, 4294967297ULL, -4294967295LL, true})) {
      auto bad = Json::parse(a1);
      bad[Json::json_pointer(path)] = value;
      const auto name = std::string("invalid A1 ") + path + " = " + value.dump();
      eligibility(bad.dump(), GpuEligibility::UnsupportedShape, name.c_str());
    }
  }
  for (const auto& value : Json::array({true, false, 1e100})) {
    auto bad = Json::parse(a1);
    bad["weights"][0] = value;
    eligibility(bad.dump(), GpuEligibility::UnsupportedShape, "invalid A1 weight");
    bad = Json::parse(a1);
    bad["config"]["head_scale"] = value;
    eligibility(bad.dump(), GpuEligibility::UnsupportedShape, "invalid A1 head scale");
  }
  eligibility(R"({"architecture":"SlimmableContainer","version":"0.7.0"})",
              GpuEligibility::UnsupportedShape, "empty container placeholder");
  for (const auto architecture : {"ConvNet", "LSTM", "Linear"}) {
    const auto cpuModel = Json{{"architecture", architecture}, {"version", "0.5.1"},
                               {"sample_rate", 48000}}.dump();
    const auto described = t3k::describeGpuModel(bytes(cpuModel));
    check(described.eligibility == GpuEligibility::NonWaveNet && described.layers.empty() &&
              described.dilations.empty() && described.weights.empty() &&
              !t3k::importA2Model(bytes(cpuModel), 0),
          (std::string("CPU-only ") + architecture + " has no GPU descriptor").c_str());
  }
  eligibility("invalid", GpuEligibility::UnsupportedShape, "invalid JSON");
  const auto root = t3k::fixtures::a2Container();
  testSelection(root);
  testRateAndSerializedImportDiagnostics(root);
  testStandaloneA2(root);
  testRejections(root);
  std::cout << "GPU eligibility: " << cases - failures << '/' << cases << " cases passed\n";
  return failures ? 1 : 0;
}
