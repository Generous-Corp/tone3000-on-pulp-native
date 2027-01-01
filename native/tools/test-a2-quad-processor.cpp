#define T3K_TEST_QUAD_HOOKS 1
#include <functional>
// Tests only: a synchronous observation point inside CallbackWindow::begin, after it holds the writing state.
inline std::function<void()> windowHook;
#define T3K_TEST_WINDOW_HOOK() do { if (windowHook) windowHook(); } while (0)
#include "src/QuadLaunch.hpp"
#include "src/QuadProcessor.hpp"
#include "A2Fixture.hpp"

#include <pulp/format/headless.hpp>
#include <pulp/runtime/crypto.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <numeric>
#include <set>
#include <thread>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using Host = pulp::format::HeadlessHost;
constexpr std::size_t lanes = 4;
constexpr int rate = 48000;
int block = 128;  // The callback size in use. The capture tests change it.

int failures = 0, checks = 0;
void check(bool condition, const std::string& message) {
  ++checks;
  if (!condition) {
    ++failures;
    std::cerr << "FAIL: " << message << '\n';
  }
}

std::unique_ptr<pulp::format::Processor> createQuad() { return std::make_unique<t3k::QuadProcessor>(); }
std::unique_ptr<pulp::format::Processor> createQuadHeardTwo() {
  return std::make_unique<t3k::QuadProcessor>(t3k::QuadProcessor::Options{2});
}
std::unique_ptr<pulp::format::Processor> createSingle() { return std::make_unique<t3k::Processor>(std::string{}); }

t3k::QuadProcessor& quadOf(Host& host) { return static_cast<t3k::QuadProcessor&>(*host.processor()); }

// Four deliberately different lane models, so isolation is observable.
std::array<std::vector<std::uint8_t>, lanes> laneModels() {
  return {t3k::fixtures::a2SignalBytes(), t3k::fixtures::a2SignalBytes(0.0f, 1.0f, 1.0f),
          t3k::fixtures::a2SignalBytes(0.25f, 1.0f, 1.5f), t3k::fixtures::a2SignalBytes(0.25f, 1.0f, 0.5f)};
}

void seed(t3k::Processor& processor, const std::vector<std::uint8_t>& bytes, bool full) {
  processor.loadCatalogAsset(bytes, true, false);
  auto options = processor.blockTierOptions(0);
  auto settings = processor.blockSettings(0);
  if (!options || !settings) throw std::runtime_error("lane model did not load");
  settings->modelSize = options->sizeFor(full);
  if (!processor.setBlockSettings(0, *settings)) throw std::runtime_error("lane tier did not select");
}

std::vector<float> stimulus(std::size_t blockIndex) {
  std::vector<float> values(static_cast<std::size_t>(block) * 2);
  for (std::size_t frame = 0; frame < block; ++frame) {
    const auto phase = static_cast<float>(blockIndex * block + frame) * 0.011f;
    values[frame * 2] = 0.2f * std::sin(phase);
    values[frame * 2 + 1] = 0.15f * std::cos(phase * 1.3f);
  }
  return values;
}

struct Blocks {
  std::array<std::vector<float>, lanes> lane;
  std::vector<float> device;
};

// Drive the whole wrapper through the host and keep every lane's own output.
Blocks run(Host& host, std::size_t blocks, std::size_t firstBlock = 0) {
  auto& quad = quadOf(host);
  Blocks out;
  for (std::size_t b = 0; b < blocks; ++b) {
    const auto in = stimulus(firstBlock + b);
    pulp::audio::Buffer<float> source(2, block), destination(2, block);
    for (std::size_t frame = 0; frame < block; ++frame) {
      source.channel(0)[frame] = in[frame * 2];
      source.channel(1)[frame] = in[frame * 2 + 1];
    }
    auto view = destination.view();
    host.process(view, std::as_const(source).view());
    for (std::size_t frame = 0; frame < block; ++frame)
      for (std::size_t channel = 0; channel < 2; ++channel) {
        out.device.push_back(destination.channel(channel)[frame]);
        for (std::size_t i = 0; i < lanes; ++i) {
          const auto lane = quad.laneOutput(i);
          out.lane[i].push_back(lane.num_channels() == 2 ? lane.channel_ptr(channel)[frame] : 12345.0f);
        }
      }
  }
  return out;
}

std::vector<float> isolated(const std::vector<std::uint8_t>& bytes, bool full, std::size_t blocks,
                            std::size_t firstBlock = 0) {
  Host host(createSingle);
  seed(static_cast<t3k::Processor&>(*host.processor()), bytes, full);
  host.prepare(rate, block, 2, 2);
  std::vector<float> out;
  for (std::size_t b = 0; b < firstBlock + blocks; ++b) {
    const auto in = stimulus(b);
    pulp::audio::Buffer<float> source(2, block), destination(2, block);
    for (std::size_t frame = 0; frame < block; ++frame) {
      source.channel(0)[frame] = in[frame * 2];
      source.channel(1)[frame] = in[frame * 2 + 1];
    }
    auto view = destination.view();
    host.process(view, std::as_const(source).view());
    if (b >= firstBlock)
      for (std::size_t frame = 0; frame < block; ++frame)
        for (std::size_t channel = 0; channel < 2; ++channel) out.push_back(destination.channel(channel)[frame]);
  }
  return out;
}

float peak(const std::vector<float>& a, const std::vector<float>& b) {
  if (a.size() != b.size() || a.empty()) return 1e9f;
  float worst = 0;
  for (std::size_t i = 0; i < a.size(); ++i) worst = std::max(worst, std::abs(a[i] - b[i]));
  return worst;
}

std::unique_ptr<Host> makeQuad(bool seedLanes = true, bool qualification = false) {
  auto host = std::make_unique<Host>(createQuad);
  if (seedLanes) {
    const auto models = laneModels();
    for (std::size_t i = 0; i < lanes; ++i) seed(quadOf(*host).lane(i), models[i], i % 2 == 1);
  }
  if (qualification) {
    t3k::QuadProcessor::Qualification config;
    // Isolation is active from launch. The worker refuses this absent fixture;
    // tests exercise the manual capture and window rollback APIs themselves.
    config.fixture = "absent-manual-capture-fixture.wav";
    quadOf(*host).configureQualification(std::move(config));
  }
  host->prepare(rate, block, 2, 2);
  return host;
}

void checkLaunch() {
  using t3k::parseLaunch;
  const auto parse = [](std::vector<std::string_view> args) { return parseLaunch(args); };
  const auto def = parse({});
  check(def.error.empty() && !def.quad() && def.lanes == 1 && !def.gpu && !def.fullTier, "default launch must stay one lane, CPU");
  const auto plain = parse({"--model", "a.nam", "--cabinet", "b.wav"});
  check(plain.error.empty() && !plain.quad() && plain.model == "a.nam" && plain.cabinet == "b.wav",
        "the existing model and cabinet options must parse unchanged");
  check(parse({"--upstream"}).upstream, "--upstream must stay");
  check(parse({"--a2-lanes-support"}).lanesSupport, "--a2-lanes-support must parse");
  check(parse({"--a2-lanes", "4"}).quad(), "--a2-lanes 4 opts in");
  check(!parse({"--a2-lanes", "1"}).quad() && parse({"--a2-lanes", "1"}).error.empty(), "--a2-lanes 1 is the default");
  for (const char* bad : {"0", "2", "3", "5", "8", "04", "four", "-4", ""})
    check(!parse({"--a2-lanes", bad}).error.empty(), std::string("lane count ") + bad + " must be refused");
  check(!parse({"--a2-lanes", "4", "--a2-lanes", "4"}).error.empty(), "a repeated --a2-lanes is refused");
  check(!parse({"--a2-gpu", "on"}).error.empty(), "a four-lane option alone is refused");
  check(!parse({"--a2-tier", "full"}).error.empty(), "a tier without four lanes is refused");
  check(!parse({"--a2-lanes"}).error.empty(), "a missing value is refused");
  check(!parse({"--a2-lanes", "4", "--a2-heard-lane", "4"}).error.empty(), "heard lane 4 is refused");
  check(!parse({"--a2-lanes", "4", "--lane-model", "7=x.nam"}).error.empty(), "lane 7 is refused");
  check(!parse({"--a2-lanes", "4", "--lane-model", "x.nam"}).error.empty(), "a lane model needs a lane");
  check(!parse({"--a2-lanes", "4", "--a2-lane-fixture", "f.wav"}).error.empty(), "fixture without evidence directory is refused");
  check(!parse({"--a2-lanes", "4", "--a2-lane-fixture-sha256", "ABC"}).error.empty(), "a malformed fixture SHA-256 is refused");
  const std::string digest(64, 'a');
  check(!parse({"--a2-lane-fixture-sha256", digest}).error.empty(), "a fixture digest without four lanes is refused");
  const auto pinned = parse({"--a2-lanes", "4", "--a2-lane-fixture-sha256", digest});
  check(pinned.error.empty() && pinned.fixtureSha256 == digest, "a fixture digest must parse");
  const auto full = parse({"--a2-lanes", "4", "--a2-heard-lane", "2", "--lane-model", "1=m.nam", "--a2-gpu", "on",
                           "--a2-tier", "full", "--a2-lane-fixture", "f.wav", "--a2-lane-evidence", "out"});
  check(full.error.empty() && full.heardLane == 2 && full.laneModel[1] == "m.nam" && full.gpu && *full.gpu &&
            full.fullTier && *full.fullTier && full.fixture == "f.wav" && full.evidenceDirectory == "out",
        "a full four-lane command line must parse");
}

void checkIdentity() {
  auto first = makeQuad(false);
  auto second = makeQuad(false);
  std::set<std::uint32_t> ids;
  for (auto* host : {first.get(), second.get()})
    for (std::size_t i = 0; i < lanes; ++i) ids.insert(quadOf(*host).processorId(i));
  check(ids.size() == 2 * lanes && *ids.begin() > 0, "processor IDs must be positive and distinct across lanes and instances");
  const auto before = quadOf(*first).processorId(2);
  first->release();
  first->prepare(rate, block, 2, 2);
  check(quadOf(*first).processorId(2) == before, "a processor ID must survive release and prepare");
  check(quadOf(*first).processorId(4) == 0, "no ID for a fifth lane");
  check(t3k::QuadProcessor::processId() > 0 && t3k::QuadProcessor::processId() == t3k::currentProcessId(),
        "the app process ID must be positive");
  std::set<const t3k::Processor*> objects;
  for (std::size_t i = 0; i < lanes; ++i) objects.insert(&quadOf(*first).lane(i));
  check(objects.size() == lanes, "four distinct processor objects");
}

void checkIsolation() {
  constexpr std::size_t blocks = 96;
  const auto models = laneModels();
  auto host = makeQuad();
  const auto quad = run(*host, blocks);
  for (std::size_t i = 0; i < lanes; ++i) {
    const auto alone = isolated(models[i], i % 2 == 1, blocks);
    check(peak(quad.lane[i], alone) <= 1e-6f, "lane " + std::to_string(i) + " differs from the same processor run alone");
  }
  std::size_t distinct = 0;
  for (std::size_t i = 0; i < lanes; ++i)
    for (std::size_t j = i + 1; j < lanes; ++j) {
      const bool apart = peak(quad.lane[i], quad.lane[j]) > 1e-4f;
      distinct += apart;
      if (!apart) std::cerr << "lanes " << i << " and " << j << " are equal\n";
    }
  check(distinct == 6, "lanes with different models and tiers must give different outputs");
  check(peak(quad.device, quad.lane[0]) == 0.0f, "the device must hear exactly the heard lane, lane 0 by default");

  Host other(createQuadHeardTwo);
  for (std::size_t i = 0; i < lanes; ++i) seed(quadOf(other).lane(i), models[i], i % 2 == 1);
  other.prepare(rate, block, 2, 2);
  const auto heard = run(other, 8);
  check(peak(heard.device, heard.lane[2]) == 0.0f && peak(heard.device, heard.lane[0]) > 1e-4f,
        "the device must hear exactly lane 2 when lane 2 is the heard lane");
}

void checkStateIsolation() {
  constexpr std::size_t blocks = 64;
  auto base = makeQuad();
  const auto reference = run(*base, blocks);
  auto changed = makeQuad();
  // Change one parameter of lane 3 only, in that lane's own store.
  quadOf(*changed).lane(3).state().set_value(t3k::outputLevelId, 0.05f);
  const auto result = run(*changed, blocks);
  for (std::size_t i = 0; i < 3; ++i)
    check(peak(result.lane[i], reference.lane[i]) == 0.0f, "a change to lane 3 moved lane " + std::to_string(i));
  check(peak(result.lane[3], reference.lane[3]) > 1e-4f, "a change to lane 3 must change lane 3");
  // The heard lane's parameter lives in the host's own store.
  auto heardChange = makeQuad();
  heardChange->state().set_value(t3k::outputLevelId, 0.05f);
  const auto heard = run(*heardChange, blocks);
  check(peak(heard.lane[0], reference.lane[0]) > 1e-4f && peak(heard.lane[1], reference.lane[1]) == 0.0f &&
            peak(heard.lane[2], reference.lane[2]) == 0.0f && peak(heard.lane[3], reference.lane[3]) == 0.0f,
        "the host's store must drive only the heard lane");
}

void checkReset() {
  constexpr std::size_t blocks = 24;
  auto host = makeQuad();
  const auto first = run(*host, blocks);
  host->release();
  host->prepare(rate, block, 2, 2);
  const auto again = run(*host, blocks);
  for (std::size_t i = 0; i < lanes; ++i)
    check(peak(first.lane[i], again.lane[i]) <= 1e-6f, "release then prepare must reset lane " + std::to_string(i));
  // The lanes are not processed after a release.
  host->release();
  pulp::audio::Buffer<float> source(2, block), destination(2, block);
  for (std::size_t frame = 0; frame < block; ++frame) destination.channel(0)[frame] = 7.0f;
  auto view = destination.view();
  quadOf(*host).process(view, std::as_const(source).view(), *std::make_unique<pulp::midi::MidiBuffer>(),
                        *std::make_unique<pulp::midi::MidiBuffer>(), {rate, block});
  check(destination.channel(0)[0] == 0.0f && !quadOf(*host).ready(), "a released wrapper must output silence");
}

std::string readAll(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

std::vector<float> toneFixture(std::size_t frames, float phase) {
  std::vector<float> values(frames);
  for (std::size_t n = 0; n < frames; ++n) values[n] = 0.2f * std::sin(static_cast<float>(n) * 0.013f + phase) + 0.01f;
  return values;
}

// The callback size the device delivers is what sizes the capture, not the prepare maximum.
void checkCapture() {
  using Recorder = t3k::A2LaneAudioRecorder;
  block = 64;
  auto host = makeQuad();
  auto& quad = quadOf(*host);
  // The real Standalone prepares for at least 4096 frames and then delivers small callbacks.
  host->release();
  host->prepare(rate, 4096, 2, 2);
  check(!quad.prepareCapture() && has(quad.lastRefusal(), "no audio callback"), "no capture before a callback arrives");
  (void)run(*host, 40);
  check(quad.observedBlockFrames() == 64 && !quad.blockFramesVaried() && quad.callbacksSeen() == 40,
        "the observed callback size, not the prepare maximum, sizes the capture");
  const std::size_t frames = Recorder::maximumCallbacks * 128 + 3;
  check(!quad.prepareCapture() && !quad.armAudioCapture(1), "no capture without a fixture");
  check(quad.setCaptureFixture(toneFixture(frames, 0), toneFixture(frames, 1), std::string(64, 'a')) &&
            quad.prepareCapture(),
        "a 4096-frame prepare with 64-frame callbacks must capture");
  // On the CPU no lane has a GPU window, so the full capture cannot arm and leaves nothing armed.
  check(!quad.armCapture(1) && !quad.captureActive() && has(quad.lastRefusal(), "A2 GPU"),
        "a full capture must refuse lanes that are not on the A2 GPU, saying why");
  check(quad.armAudioCapture(1) && quad.captureActive(), "an audio-only capture must arm");
  check(!quad.armAudioCapture(1), "a second arm while armed is refused");
  (void)run(*host, 512, 40);
  check(quad.captureFinished(), "the capture must finish after 512 callbacks at 48 kHz");
  const auto result = quad.takeCapture();
  check(result && result->recorderValid && result->callbacks == 512 && result->blockFrames == 64 &&
            result->sampleRate == rate && !result->windowsAligned && !result->complete && !result->reasons.empty(),
        "audio-only capture is valid audio but never a complete capture, and says why");
  if (!result) return;
  check(result->heardLane == 0, "the default heard lane is recorded");
  check(result->processId == t3k::currentProcessId() && result->lanes.size() == lanes && result->entries.size() == 512,
        "capture carries the process, four lanes and one entry row per callback");
  bool rising = true, validity = true;
  for (std::size_t j = 0; j < result->entries.size(); ++j) {
    rising = rising && result->entries[j].steadyNs > 0 && (j == 0 || result->entries[j].steadyNs > result->entries[j - 1].steadyNs);
    // The headless host, like the Standalone, never supplies host time: zero and not valid.
    validity = validity && result->entries[j].hostTimeNs == 0 && !result->entries[j].hostTimeValid &&
               result->entries[j].frames == 64;
  }
  check(rising, "observed entry time must increase from callback to callback");
  {
    // `finished` is published after the last outer exit stamp, so the final row is whole the moment it is visible.
    bool exits = true;
    for (const auto& row : result->entries)
      exits = exits && row.exitSteadyNs >= row.steadyNs && row.exitSteadyNs != 0 && row.exitMachTicks >= row.machTicks;
    check(exits && result->entries.back().exitSteadyNs != 0, "every outer callback, including the last, has an exit stamp");
  }
  check(validity, "host time is recorded as given: 0 and not valid");
  std::set<std::uint32_t> ids;
  std::set<std::vector<float>> inputs, outputs;
  for (const auto& lane : result->lanes) {
    ids.insert(lane.processorId);
    inputs.insert(lane.input);
    outputs.insert(lane.output);
    check(lane.input.size() == 512u * 64u * 2u && lane.output.size() == lane.input.size(), "each lane keeps the full window");
  }
  check(ids.size() == lanes && inputs.size() == lanes && outputs.size() == lanes,
        "four distinct processor IDs, excitations and outputs");
  // Each lane's recorded output must be exactly what that processor, alone, renders from its recorded input.
  const auto models = laneModels();
  constexpr std::size_t window = 512 * 64;
  for (std::size_t i = 0; i < lanes; ++i) {
    Host alone(createSingle);
    seed(static_cast<t3k::Processor&>(*alone.processor()), models[i], i % 2 == 1);
    alone.prepare(rate, 4096, 2, 2);
    // The quad ran 40 live callbacks before the capture. Replay them, then the recorded input.
    for (std::size_t b = 0; b < 40; ++b) {
      const auto in = stimulus(b);
      pulp::audio::Buffer<float> source(2, block), destination(2, block);
      for (int frame = 0; frame < block; ++frame) {
        source.channel(0)[frame] = in[frame * 2];
        source.channel(1)[frame] = in[frame * 2 + 1];
      }
      auto view = destination.view();
      alone.process(view, std::as_const(source).view());
    }
    std::vector<float> replay(window * 2);
    for (std::size_t b = 0; b < 512; ++b) {
      pulp::audio::Buffer<float> source(2, block), destination(2, block);
      for (std::size_t channel = 0; channel < 2; ++channel)
        for (int frame = 0; frame < block; ++frame)
          source.channel(channel)[frame] = result->lanes[i].input[channel * window + b * block + frame];
      auto view = destination.view();
      alone.process(view, std::as_const(source).view());
      for (std::size_t channel = 0; channel < 2; ++channel)
        for (int frame = 0; frame < block; ++frame)
          replay[channel * window + b * block + frame] = destination.channel(channel)[frame];
    }
    check(peak(replay, result->lanes[i].output) <= 1e-6f,
          "lane " + std::to_string(i) + " recorded output is not its processor's render of its recorded input");
  }
  const auto directory = std::filesystem::path("quad-evidence-test");
  std::filesystem::remove_all(directory);
  const auto path = t3k::QuadProcessor::writeEvidence(*result, directory);
  check(path.has_value(), "evidence must be written");
  if (!path) return;
  const auto json = readAll(*path);
  check(has(json, "\"fixture_sha256\": \"" + std::string(64, 'a') + "\"") &&
            has(json, "\"fixture_frames\": " + std::to_string(frames)) && has(json, "\"path_offset_frames\": 3") &&
            has(json, "\"path_gain\": -0.25"),
        "evidence must carry the loaded fixture SHA-256, its length and each lane's path");
  check(has(json, "\"process_id\": " + std::to_string(t3k::currentProcessId())) && has(json, "\"windows_aligned\": false") &&
            has(json, "\"complete\": false") && has(json, "\"incomplete_reasons\": [\"") &&
            has(json, "observed entry times, not scheduled starts") && has(json, "mach_timebase_numer"),
        "evidence must name the process, state its clock domain, and not claim a complete window");
  std::set<std::string> digests;
  for (std::size_t i = 0; i < lanes; ++i) {
    check(has(json, "\"processor_id\": " + std::to_string(quad.processorId(i))), "evidence lists every processor ID");
    const auto stem = directory / ("lane-" + std::to_string(i));
    check(std::filesystem::exists(stem.string() + "-input.wav") && std::filesystem::exists(stem.string() + "-output.wav") &&
              std::filesystem::exists(stem.string() + "-callbacks.jsonl"),
          "each lane has its own recordings and rows file");
    digests.insert(readAll(stem.string() + "-input.wav"));
    digests.insert(readAll(stem.string() + "-output.wav"));
  }
  check(digests.size() == 2 * lanes, "eight distinct recordings");
  const auto entries = readAll(directory / "callback-entry.jsonl");
  check(has(entries, "\"host_time_ns\":0,\"host_time_valid\":false") &&
            std::count(entries.begin(), entries.end(), '\n') == 512,
        "one raw entry row per callback, host time as given");
  std::filesystem::remove_all(directory);
  check(!quad.captureActive() && !quad.takeCapture(), "nothing left to take");
  block = 128;
}

void checkRefusals() {
  using Recorder = t3k::A2LaneAudioRecorder;
  const std::size_t frames = Recorder::maximumCallbacks * 128 + 3;
  // A callback over 128 frames cannot be captured, and the reason says so.
  block = 256;
  {
    auto host = makeQuad(false);
    host->release();
    host->prepare(rate, 4096, 2, 2);
    (void)run(*host, 8);
    auto& quad = quadOf(*host);
    quad.setCaptureFixture(toneFixture(frames, 0), toneFixture(frames, 1));
    check(!quad.prepareCapture() && has(quad.lastRefusal(), "256 frames"), "a 256-frame callback must be refused with its size");
  }
  // A size that varies cannot be captured either.
  {
    auto host = makeQuad(false);
    host->release();
    host->prepare(rate, 4096, 2, 2);
    block = 64;
    (void)run(*host, 8);
    block = 128;
    (void)run(*host, 8);
    auto& quad = quadOf(*host);
    quad.setCaptureFixture(toneFixture(frames, 0), toneFixture(frames, 1));
    check(quad.blockFramesVaried() && !quad.prepareCapture() && has(quad.lastRefusal(), "varies"),
          "a varying callback size must be refused");
  }
  // A size that changes after arming makes the capture invalid, never complete.
  {
    block = 64;
    auto host = makeQuad();
    host->release();
    host->prepare(rate, 4096, 2, 2);
    (void)run(*host, 8);
    auto& quad = quadOf(*host);
    check(quad.setCaptureFixture(toneFixture(frames, 0), toneFixture(frames, 1)) && quad.prepareCapture() &&
              quad.armAudioCapture(1),
          "arm at 64 frames");
    (void)run(*host, 100, 8);
    block = 128;
    (void)run(*host, 412, 108);
    const auto result = quad.takeCapture();
    check(quad.blockFramesVaried(), "the change of callback size is observed");
    check(!result || (!result->recorderValid && !result->complete), "a capture whose callback size changed is invalid");
  }
  block = 128;
}

// A complete four-lane result, built from rows, to prove what evaluate() accepts and what it refuses.
t3k::QuadProcessor::CaptureResult syntheticResult(int sampleRate = rate, std::size_t blockSize = 128, std::size_t count = 512,
                                                       std::int64_t startPhase = 0) {
  using Q = t3k::QuadProcessor;
  Q::CaptureResult result;
  result.processId = t3k::currentProcessId();
  result.sampleRate = sampleRate;
  result.blockFrames = static_cast<std::uint32_t>(blockSize);
  result.callbacks = count;
  // One converter phase in [0, den) explains the whole counter: delivered(k) = floor((phase + k * num) / den).
  const std::int64_t num = static_cast<std::int64_t>(blockSize) * 48000, den = static_cast<std::int64_t>(sampleRate) * 128;
  const auto delivered = [&](std::size_t k) { return static_cast<std::uint64_t>((startPhase + static_cast<std::int64_t>(k) * num) / den); };
  result.recorderValid = result.recorderComplete = true;
  result.machNumer = result.machDenom = 1;
  result.heardLane = result.launchHeardLane = 0;
  result.heardMask = 1;
  result.fixtureSha256 = std::string(64, 'b');
  // The recorder needs count * block frames plus the largest path offset (3).
  result.fixtureFrames = count * blockSize + 3;
  if (result.fixtureFrames != count * blockSize + t3k::A2LaneAudioRecorder::pathOffset(lanes - 1))
    throw std::logic_error("the synthetic fixture must be frames + the largest path offset long");
  for (std::size_t j = 0; j < count; ++j)
    result.entries.push_back({1'000'000'000ull + j * 2'666'667ull, 5'000'000ull + j * 2'666'667ull, 0, static_cast<std::uint32_t>(blockSize), false,
                              1'000'000'000ull + j * 2'666'667ull + 900'000ull, 5'000'000ull + j * 2'666'667ull + 900'000ull});
  for (std::size_t i = 0; i < lanes; ++i) {
    Q::LaneResult lane;
    lane.index = i;
    lane.processorId = static_cast<std::uint32_t>(i + 1);
    // What the recorder gives lane i: fixture[n + offset] * gain of one lane 0 fixture (stereo planes, frames + 3 long).
    lane.input.resize(count * blockSize * 2);
    for (std::size_t n = 0; n < count * blockSize; ++n)
      for (std::size_t c = 0; c < 2; ++c)
        lane.input[c * count * blockSize + n] = (0.1f + 0.0001f * static_cast<float>((n + t3k::A2LaneAudioRecorder::pathOffset(i)) % 997) +
                                 0.01f * static_cast<float>(c)) * t3k::A2LaneAudioRecorder::pathGain(i);
    lane.output.assign(count * blockSize * 2, 0.2f + static_cast<float>(i));
    lane.capture = std::make_unique<t3k::Processor::A2Capture>();
    lane.capture->singleRig = true;
    lane.capture->modelId = "tone3000-a2-lite-0-" + std::string(64, 'a');
    lane.capture->modelSha256 = std::string(64, 'b');
    lane.capture->rigGeneration = 7;
    // The A2 delay contract: six 128-frame quanta, rounded at the host rate (verify_live_host_receipt A2_ADDED_LATENCY).
    lane.capture->addedLatency = (6 * 128 * sampleRate + 24000) / 48000;
    lane.capture->timing = std::make_unique<t3k::a2::CallbackWindow::Window>();
    auto& window = *lane.capture->timing;
    window.earliestNs = 1;
    window.count = count;
    window.target = sampleRate == 44100 ? t3k::a2::CallbackWindow::capacity : 512;
    window.rate = sampleRate;
    window.frames = static_cast<std::uint32_t>(blockSize);
    for (std::size_t j = 0; j < count; ++j) {
      auto& row = window.blocks[j];
      // Each lane starts at its own time inside the shared cycle, later for later lanes.
      row.cycleNs = result.entries[j].steadyNs;
      row.startNs = row.cycleNs + 1000 + 120'000 * i + 234 * (i == 3);
      row.endNs = row.startNs + 100'000;
      row.startTicks = result.entries[j].machTicks + (row.startNs - row.cycleNs);
      row.endTicks = row.startTicks + 100'000;
      row.before.live = row.after.live = true;
      row.frames = static_cast<std::uint32_t>(blockSize);
      row.rigGeneration = 7;
      row.sampleRate = sampleRate;
      row.realtime = true;
      row.before.gpuBlocks = 1000 + delivered(j);
      row.after.gpuBlocks = 1000 + delivered(j + 1);
    }
    result.lanes.push_back(std::move(lane));
  }
  t3k::QuadProcessor::evaluate(result);
  return result;
}

void checkRawRowsAndCompleteness() {
  using Q = t3k::QuadProcessor;
  auto good = syntheticResult();
  check(good.complete && good.reasons.empty() && good.windowsAligned, "a fully delivered, aligned window is complete");
  const auto directory = std::filesystem::path("quad-rows-test");
  const auto rowsOf = [&](Q::CaptureResult& result, std::size_t lane) {
    std::filesystem::remove_all(directory);
    check(Q::writeEvidence(result, directory).has_value(), "evidence must be written");
    return readAll(directory / ("lane-" + std::to_string(lane) + "-callbacks.jsonl"));
  };
  {
    const auto text = rowsOf(good, 2);
    check(std::count(text.begin(), text.end(), '\n') == 512 && has(text, "\"host_time_ns\":0") &&
              has(text, "\"before\":{\"gpu_blocks\":1000,"),
          "one unfiltered row per callback per lane");
    const auto json = readAll(directory / "lane-evidence.json");
    check(has(json, "\"complete\": true") && has(json, "\"incomplete_reasons\": []") && has(json, "\"callbacks_sha256\""),
          "a complete window says so and lists the rows' digests");
  }
  {
    // Each lane's own start survives: lane 3 was planted 361234 ns after the cycle, and is not collapsed onto it.
    const auto text = rowsOf(good, 3);
    check(has(text, "\"since_cycle_entry_ns\":361234,") && !has(text, "\"since_cycle_entry_ns\":0,"),
          "lane 3's own start delay must be kept, not the shared cycle time");
    check(has(text, "\"cycle_ns\":1000000000,\"start_ns\":1000361234") && has(text, "\"schedule_valid\":false") &&
              has(text, "\"host_time_valid\":false") && has(text, "\"position_valid\":false") &&
              has(text, "\"outer_index\":511") && has(text, "\"lane\":3"),
          "rows carry lane, outer index, cycle, own start and the validity bits");
    check(has(readAll(directory / "callback-entry.jsonl"), "\"outer_exit_steady_ns\":1000900000"),
          "the outer exit is recorded");
  }
  {
    // The bare payload is byte-for-byte the WAV's data chunk, and the manifest links every lane's files for one window.
    std::filesystem::remove_all(directory);
    check(Q::writeEvidence(good, directory).has_value(), "evidence must be written for the payload test");
    const auto json = readAll(directory / "lane-evidence.json");
    const auto bytes = [&](const std::filesystem::path& path) {
      std::ifstream file(path, std::ios::binary);
      return std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    };
    const auto sha = [&](const std::string& data) {
      return pulp::runtime::sha256_hex(reinterpret_cast<const std::uint8_t*>(data.data()), data.size());
    };
    check(has(json, "\"window_id\": \"w-") && has(json, "\"first_outer_index\": 0") &&
              has(json, "\"last_outer_index\": 511") && has(json, "\"callback_entry_sha256\": \"" + sha(bytes(directory / "callback-entry.jsonl")) + "\""),
          "the manifest names the window and pins the callback entry file");
    for (std::size_t lane = 0; lane < lanes; ++lane) {
      const auto stem = "lane-" + std::to_string(lane);
      const auto rawPath = directory / (stem + "-raw-a2.json");
      check(std::filesystem::is_regular_file(rawPath), "the quad control worker wrote each detached lane's raw export");
      const auto raw = nlohmann::json::parse(bytes(rawPath));
      check(raw.at("schema") == "tone3000.raw-a2-capture.v1" &&
            raw.at("process_id") == good.processId && raw.at("instance_id") == good.lanes[lane].processorId &&
            raw.at("callback_count") == 512 && raw.at("callbacks").size() == 512 &&
            raw.at("schedule_valid") == false && raw.at("model_id") == good.lanes[lane].capture->modelId &&
            raw.at("callbacks").at(0).at("before").at("gpu_blocks") == 1000,
            "each raw lane preserves the process, processor, model and original delivery rows");
      for (const std::string direction : {"input", "output"}) {
        const auto wav = bytes(directory / (stem + "-" + direction + ".wav"));
        const auto pcm = bytes(directory / (stem + "-" + direction + ".f32le"));
        check(wav.size() == 44 + pcm.size() && wav.compare(44, std::string::npos, pcm) == 0 && pcm.size() == 512 * 128 * 2 * 4,
              stem + " " + direction + ": f32le must equal the WAV data chunk byte for byte");
        check(has(json, "\"" + direction + "_wav_sha256\": \"" + sha(wav) + "\"") &&
                  has(json, "\"" + direction + "_f32le_sha256\": \"" + sha(pcm) + "\"") &&
                  has(json, "\"" + direction + "_f32le_file\": \"" + stem + "-" + direction + ".f32le\"") &&
                  has(json, "\"" + direction + "_wav_file\": \"" + stem + "-" + direction + ".wav\"") &&
                  has(json, "\"" + direction + "_f32le_frames\": 65536, \"" + direction + "_f32le_channels\": 2"),
              stem + " " + direction + ": the manifest links WAV and payload digests, files, frames and channels");
      }
      check(has(json, "\"index\": " + std::to_string(lane) + ", \"processor_id\": " + std::to_string(lane + 1)) &&
                has(json, "\"callbacks_sha256\": \"" + sha(bytes(directory / (stem + "-callbacks.jsonl"))) + "\""),
            stem + ": processor id and callbacks digest are in the manifest");
    }
  }
  {
    // A nonzero heard lane is recorded, and that lane's output is the pinned rendered output.
    auto heard = syntheticResult();
    heard.heardLane = heard.launchHeardLane = 2;
    heard.heardMask = 4;
#if !defined(__APPLE__)
    // This retained fixture is consumed by the raw-evidence checker. Match the
    // non-Apple producer, whose Mach conversion has no clock and returns zero.
    heard.machNumer = heard.machDenom = 0;
    for (auto& entry : heard.entries) entry.machTicks = entry.exitMachTicks = 0;
    for (auto& lane : heard.lanes)
      for (auto& row : lane.capture->timing->blocks) row.startTicks = row.endTicks = 0;
    Q::evaluate(heard);
#endif
    check(heard.complete, "the retained interoperability fixture is complete on its own platform");
    const auto heardDirectory = std::filesystem::path("quad-heard2-evidence");  // Kept: the Python checker reads it.
    std::filesystem::remove_all(heardDirectory);
    check(Q::writeEvidence(heard, heardDirectory).has_value(), "evidence for a nonzero heard lane must be written");
    const auto json = readAll(heardDirectory / "lane-evidence.json");
    check(!Q::writeEvidence(heard, heardDirectory), "existing evidence directories must never be overwritten");
    check(readAll(heardDirectory / "lane-evidence.json") == json, "refusing an existing destination preserves its manifest");
    const auto key = [&](const std::string& name) {
      const auto at = json.find("\"" + name + "\": \"");
      return at == std::string::npos ? std::string() : json.substr(at + name.size() + 5, 64);
    };
    const auto laneOutput = [&](int lane) {
      const auto at = json.find("\"index\": " + std::to_string(lane) + ", \"processor_id\"");
      const auto from = json.find("\"output_f32le_sha256\": \"", at);
      return json.substr(from + 24, 64);
    };
    check(has(json, "\"heard_lane_index\": 2,") && has(json, "\"launch_heard_lane_index\": 2,") && has(json, "\"heard_lane_fixed\": true") &&
              has(json, "\"heard_output_f32le_file\": \"lane-2-output.f32le\""),
          "the manifest names the heard lane and its output payload");
    check(key("heard_output_f32le_sha256") == laneOutput(2) && key("heard_output_f32le_sha256") != laneOutput(0),
          "the pinned rendered output is the heard lane's output, not lane 0's");
    check(has(readAll(heardDirectory / "callback-entry.jsonl"), "\"heard_lane_index\":2,"), "every entry row records the heard lane");
    auto outOfRange = syntheticResult();
    outOfRange.heardLane = 9;
    check(!Q::writeEvidence(outOfRange, "quad-heard-bad").has_value(), "a heard lane outside the four is refused");
    std::filesystem::remove_all("quad-heard-bad");
  }
  struct Plant {
    const char* name;
    void (*apply)(Q::CaptureResult&);
    const char* row;     // A raw value that must appear in lane 1's rows.
    const char* reason;  // A phrase the incomplete reasons must contain.
  };
  const Plant plants[] = {
      {"protected CPU blocks", [](Q::CaptureResult& r) { r.lanes[1].capture->timing->blocks[300].after.protectedCpuBlocks = 7; },
       "\"protected_cpu_blocks\":7", "protected CPU block"},
      {"dropouts", [](Q::CaptureResult& r) { r.lanes[1].capture->timing->blocks[300].after.dropouts = 3; },
       "\"dropouts\":3", "dropped out"},
      {"fallback", [](Q::CaptureResult& r) { r.lanes[1].capture->timing->blocks[5].after.fallbackBlocks = 2; },
       "\"fallback_blocks\":2", "fallback"},
      {"discontinuity", [](Q::CaptureResult& r) { r.lanes[1].capture->timing->blocks[9].discontinuity = true; },
       "\"discontinuity\":true", "discontinuity"},
      {"protected audio", [](Q::CaptureResult& r) { r.lanes[1].capture->timing->blocks[9].after.protectedAudio = true; },
       "\"protected_audio\":true", "protected audio"},
      {"no GPU progress", [](Q::CaptureResult& r) {
         for (auto& row : r.lanes[1].capture->timing->blocks) row.after.gpuBlocks = row.before.gpuBlocks = 1000;
       }, "\"gpu_blocks\":1000", "GPU blocks advanced by 0"},
      {"missing callback", [](Q::CaptureResult& r) { r.lanes[1].capture->timing->count = 511; },
       "\"outer_index\":510", "window holds 511"},
      {"window one callback late", [](Q::CaptureResult& r) {
         for (std::size_t j = 0; j < 512; ++j)
           r.lanes[1].capture->timing->blocks[j].cycleNs = j + 1 < 512 ? r.entries[j + 1].steadyNs : 1;
       }, "\"outer_index\":0", "not the recorded callbacks"},
      {"non-monotonic observed entry time", [](Q::CaptureResult& r) { r.entries[200].steadyNs = r.entries[150].steadyNs; },
       "\"outer_index\":199", "observed entry time does not increase"},
      {"rig change", [](Q::CaptureResult& r) { r.lanes[1].capture->timing->blocks[40].rigGeneration = 8; },
       "\"rig_generation\":8", "more than one rig"},
      {"callback of another size", [](Q::CaptureResult& r) { r.entries[3].frames = 64; }, "\"outer_index\":3", "callback 3 had 64 frames"},
      // Counters that rise in one callback and are reset before the next still fail, everywhere they appear.
      {"dropout that resets", [](Q::CaptureResult& r) {
         auto& b = r.lanes[1].capture->timing->blocks; b[100].after.dropouts = 1; b[101].before.dropouts = 0; },
       "\"dropouts\":1", "dropped out"},
      {"fallback that resets", [](Q::CaptureResult& r) { r.lanes[1].capture->timing->blocks[100].after.fallbackBlocks = 1; },
       "\"fallback_blocks\":1", "fallback"},
      {"protected CPU that resets", [](Q::CaptureResult& r) { r.lanes[1].capture->timing->blocks[100].before.protectedCpuBlocks = 1; },
       "\"protected_cpu_blocks\":1", "protected CPU"},
      {"callback without an end", [](Q::CaptureResult& r) { r.lanes[1].capture->timing->blocks[100].endNs = 0; },
       "\"end_ns\":0", "own valid start and end"},
      {"offline callback", [](Q::CaptureResult& r) { r.lanes[1].capture->timing->blocks[100].realtime = false; },
       "\"realtime\":false", "not realtime"},
      {"wrong sample rate", [](Q::CaptureResult& r) { r.lanes[1].capture->timing->blocks[100].sampleRate = 44100; },
       "\"sample_rate\":44100", "sample rate other than"},
      {"GPU delta short of the quanta", [](Q::CaptureResult& r) { r.lanes[1].capture->timing->blocks[511].after.gpuBlocks--; },
       "\"gpu_blocks\":1511", "not exactly the window's 512 quanta"},
      {"GPU delta above the quanta", [](Q::CaptureResult& r) { r.lanes[1].capture->timing->blocks[511].after.gpuBlocks += 3; },
       "\"gpu_blocks\":1515", "not exactly the window's 512 quanta"},
      {"live false", [](Q::CaptureResult& r) { r.lanes[1].capture->timing->blocks[100].after.live = false; },
       "\"live\":false", "not live"},
      {"lane start before its cycle", [](Q::CaptureResult& r) { r.lanes[1].capture->timing->blocks[100].startNs = r.lanes[1].capture->timing->blocks[100].cycleNs - 1; },
       "\"outer_index\":100", "own valid start and end"},
      {"lane end after the outer exit", [](Q::CaptureResult& r) { r.lanes[1].capture->timing->blocks[100].endNs += 5'000'000; },
       "\"outer_index\":100", "own valid start and end"},
      {"outer exit missing", [](Q::CaptureResult& r) { r.entries[100].exitSteadyNs = 0; },
       "\"outer_index\":100", "no valid exit"},
      {"missed callback", [](Q::CaptureResult& r) { r.missedCallbacks = 1; }, "\"outer_index\":0", "could not be processed"},
      {"GPU counter reset between rows", [](Q::CaptureResult& r) { r.lanes[1].capture->timing->blocks[200].before.gpuBlocks = 5; },
       "\"gpu_blocks\":5", "GPU counter went backwards"},
      {"lane end ticks after the outer exit", [](Q::CaptureResult& r) { r.lanes[1].capture->timing->blocks[100].endTicks = r.entries[100].exitMachTicks + 1; },
       "\"outer_index\":100", "own valid start and end"},
#if defined(__APPLE__)
      {"no timebase", [](Q::CaptureResult& r) { r.machDenom = 0; }, "\"outer_index\":0", "mach timebase"},
      {"all tick fields absent", [](Q::CaptureResult& r) {
         for (auto& e : r.entries) e.machTicks = e.exitMachTicks = 0;
         for (auto& lane : r.lanes) for (auto& row : lane.capture->timing->blocks) row.startTicks = row.endTicks = 0; },
       "\"outer_index\":0", "own valid start and end"},
#endif
      {"overlapping outer cycles", [](Q::CaptureResult& r) { r.entries[100].exitSteadyNs = r.entries[101].steadyNs + 1; },
       "\"outer_index\":100", "before the previous one ended"},
      {"serial lanes overlap", [](Q::CaptureResult& r) {
         auto& row = r.lanes[2].capture->timing->blocks[100]; row.startNs = row.cycleNs + 1000; row.startTicks = r.entries[100].machTicks + 1000; },
       "\"outer_index\":100", "before the previous lane"},
      {"reused processor id", [](Q::CaptureResult& r) { r.lanes[3].processorId = r.lanes[2].processorId; },
       "\"outer_index\":0", "not distinct"},
      {"GPU delta moved between callbacks", [](Q::CaptureResult& r) {
         auto& b = r.lanes[1].capture->timing->blocks; b[100].after.gpuBlocks--; },
       "\"outer_index\":100", "between callbacks"},
      {"GPU forward jump between rows, total kept", [](Q::CaptureResult& r) {
         // A zero-block callback followed by a between-callback increment keeps the aggregate at the quanta.
         auto& b = r.lanes[1].capture->timing->blocks;
         b[100].after.gpuBlocks = b[100].before.gpuBlocks;
         for (std::size_t j = 101; j < 512; ++j) { b[j].before.gpuBlocks += 0; }
         b[101].before.gpuBlocks = b[100].after.gpuBlocks + 1; },
       "\"outer_index\":100", "between callbacks"},
      {"every GPU block credited to the first callback", [](Q::CaptureResult& r) {
         // Continuous and exact in aggregate, but 512 quanta cannot have come out of one 128-frame callback.
         auto& b = r.lanes[1].capture->timing->blocks;
         for (std::size_t j = 0; j < 512; ++j) { b[j].before.gpuBlocks = j ? 1512 : 1000; b[j].after.gpuBlocks = 1512; } },
       "\"gpu_blocks\":1512", "per-callback pacing"},
      {"two deliveries then none", [](Q::CaptureResult& r) {
         // Endpoints, continuity and the total are kept; a 48 kHz / 128 frame callback selects exactly one quantum.
         auto& b = r.lanes[1].capture->timing->blocks;
         b[100].after.gpuBlocks++; b[101].before.gpuBlocks++; },
       "\"outer_index\":100", "per-callback pacing"},
      {"device copy lane differs from launch", [](Q::CaptureResult& r) { r.launchHeardLane = 1; },
       "\"outer_index\":0", "chosen at launch"},
      {"device copy saw another lane too", [](Q::CaptureResult& r) { r.heardMask = 3; }, "\"outer_index\":0", "chosen at launch"},
      {"no device copy observed", [](Q::CaptureResult& r) { r.heardMask = 0; }, "\"outer_index\":0", "chosen at launch"},
      {"recorder invalid", [](Q::CaptureResult& r) { r.recorderValid = false; }, "\"outer_index\":0", "audio recorder"},
      {"size varied", [](Q::CaptureResult& r) { r.framesVaried = true; }, "\"outer_index\":0", "callback size varied"},
  };
  for (const auto& plant : plants) {
    auto result = syntheticResult();
    plant.apply(result);
    Q::evaluate(result);
    check(!result.complete && !result.reasons.empty(), std::string(plant.name) + " must force complete=false");
    bool named = false;
    for (const auto& reason : result.reasons) named = named || has(reason, plant.reason);
    check(named, std::string(plant.name) + " must name its reason (" + plant.reason + ")");
    const auto rows = rowsOf(result, 1);
    check(has(rows, plant.row), std::string(plant.name) + " must appear in the raw rows: " + plant.row);
    check(has(readAll(directory / "lane-evidence.json"), "\"complete\": false"), std::string(plant.name) + " must be written as incomplete");
  }
  // Host time is recorded as given and never judged: a non-monotonic value shows in the rows and changes nothing.
  {
    auto result = syntheticResult();
    auto& window = *result.lanes[1].capture->timing;
    window.blocks[10].hostTimeNs = 900;
    window.blocks[11].hostTimeNs = 400;
    result.entries[11].hostTimeNs = 12;
    result.entries[11].hostTimeValid = false;
    Q::evaluate(result);
    check(result.complete, "host time must not decide completeness");
    const auto rows = rowsOf(result, 1);
    check(has(rows, "\"host_time_ns\":900") && has(rows, "\"host_time_ns\":400"), "host time appears raw, unsynthesized and unfixed");
    check(has(readAll(directory / "callback-entry.jsonl"), "\"host_time_ns\":12,\"host_time_valid\":false"),
          "the host time validity flag is recorded with it");
  }
#if !defined(__APPLE__)
  // Other platforms have no Mach clock. Its absence must not invalidate the
  // steady-clock evidence or require fields their producer cannot emit.
  {
    auto result = syntheticResult();
    result.machNumer = result.machDenom = 0;
    for (auto& entry : result.entries) entry.machTicks = entry.exitMachTicks = 0;
    for (auto& lane : result.lanes)
      for (auto& row : lane.capture->timing->blocks) row.startTicks = row.endTicks = 0;
    Q::evaluate(result);
    check(result.complete && result.reasons.empty(), "non-Apple capture needs no Mach readings");
  }
#endif
  // A missing lane window or lane.
  {
    auto result = syntheticResult();
    result.lanes[3].capture->timing.reset();
    Q::evaluate(result);
    check(!result.complete && !result.windowsAligned, "a lane without a window is incomplete");
    auto three = syntheticResult();
    three.lanes.pop_back();
    Q::evaluate(three);
    check(!three.complete, "three lanes are incomplete");
  }
  std::filesystem::remove_all(directory);
}

// A callback that cannot be processed mid-capture ends it as missed, and every recorded row is whole.
// The pacing rule at other rates and block sizes, and with a nonzero starting phase.
void checkPacingAtOtherRates() {
  using Q = t3k::QuadProcessor;
  struct Cell { int rate; std::size_t block, count; };
  // Lanes whose own reasons name the pacing rule.
  const auto pacingLanes = [](const Q::CaptureResult& r) {
    std::set<std::string> named;
    for (const auto& reason : r.reasons)
      if (has(reason, "per-callback pacing")) named.insert(reason.substr(0, 7));
    return named;
  };
  const auto pace = [](Q::CaptureResult& r, std::size_t lane, const std::vector<std::uint64_t>& steps) {
    auto& rows = r.lanes[lane].capture->timing->blocks;
    std::uint64_t count = 1000;
    for (std::size_t j = 0; j < steps.size(); ++j) {
      rows[j].before.gpuBlocks = count;
      count += steps[j];
      rows[j].after.gpuBlocks = count;
    }
    Q::evaluate(r);
  };
  const auto only = [](std::size_t lane) { return std::set<std::string>{"lane " + std::to_string(lane) + " "}; };
  for (const Cell cell : {Cell{44100, 128, 588}, Cell{48000, 64, 512}, Cell{96000, 128, 512}}) {
    const auto label = std::to_string(cell.rate) + "/" + std::to_string(cell.block);
    const std::int64_t den = static_cast<std::int64_t>(cell.rate) * 128;
    for (const std::int64_t phase : {std::int64_t{0}, den / 2, den * 7 / 10, den - 1}) {
      auto result = syntheticResult(cell.rate, cell.block, cell.count, phase);
      check(result.complete, label + " phase " + std::to_string(phase) + ": a paced capture must be complete: " +
                                 (result.reasons.empty() ? std::string() : result.reasons.front()));
    }
    auto clean = syntheticResult(cell.rate, cell.block, cell.count);
    std::vector<std::uint64_t> steps(cell.count);
    for (std::size_t j = 0; j < cell.count; ++j) {
      const auto& row = clean.lanes[1].capture->timing->blocks[j];
      steps[j] = row.after.gpuBlocks - row.before.gpuBlocks;
    }
    auto sorted = steps;
    std::sort(sorted.begin(), sorted.end(), std::greater<>());
    std::vector<std::uint64_t> all(cell.count, 0);
    all[0] = std::accumulate(steps.begin(), steps.end(), std::uint64_t{0});
    // Every negative schedule on each lane in turn: disabling phase enforcement on any one lane fails a check.
    for (std::size_t lane = 0; lane < lanes; ++lane) {
      if (sorted != steps) {
        auto result = syntheticResult(cell.rate, cell.block, cell.count);
        pace(result, lane, sorted);
        check(!result.complete && pacingLanes(result) == only(lane),
              label + ": legal steps front-loaded on lane " + std::to_string(lane) + " must break that lane's phase only");
      }
      auto burst = syntheticResult(cell.rate, cell.block, cell.count);
      pace(burst, lane, all);
      check(!burst.complete && pacingLanes(burst) == only(lane),
            label + ": every block in lane " + std::to_string(lane) + "'s first callback must be refused on that lane only");
    }
  }
  // 48 kHz / 64: 0,1,1,0 then 254 x (0,1). Every step and every prefix bound is legal but no common phase exists.
  {
    auto baseline = syntheticResult(48000, 64, 512);
    check(baseline.complete && baseline.reasons.empty(), "the valid four-lane 48 kHz / 64 baseline must be complete");
    for (std::size_t i = 0; i < lanes; ++i)
      check(baseline.lanes[i].capture->timing->blocks[0].frames == 64, "every baseline lane is at 64 frames");
    std::vector<std::uint64_t> steps{0, 1, 1, 0};
    for (int i = 0; i < 254; ++i) { steps.push_back(0); steps.push_back(1); }
    check(steps.size() == 512, "the impossible schedule is 512 callbacks");
    for (std::size_t lane = 0; lane < lanes; ++lane) {
      auto result = syntheticResult(48000, 64, 512);
      pace(result, lane, steps);
      check(!result.complete && pacingLanes(result) == only(lane),
            "0,1,1,0 then 254 x 0,1 on lane " + std::to_string(lane) + " must be refused on that lane only");
    }
  }
  // A valid nonzero starting phase at 48 kHz / 64 delivers 1,0,1,0...: the same total, a different phase.
  {
    auto result = syntheticResult(48000, 64, 512);
    std::vector<std::uint64_t> steps;
    for (int i = 0; i < 256; ++i) { steps.push_back(1); steps.push_back(0); }
    pace(result, 1, steps);
    check(result.complete, "1,0,1,0... is a legal phase at 48 kHz / 64");
  }
}

void checkMissedCallbackPath() {
  block = 64;
  auto host = makeQuad();
  auto& quad = quadOf(*host);
  host->release();
  host->prepare(rate, 4096, 2, 2);
  (void)run(*host, 40);
  const std::size_t frames = t3k::A2LaneAudioRecorder::maximumCallbacks * 128 + 3;
  check(quad.setCaptureFixture(toneFixture(frames, 0), toneFixture(frames, 1), std::string(64, 'a')) && quad.prepareCapture() &&
            quad.armAudioCapture(1),
        "arm for the missed-callback path");
  (void)run(*host, 100, 40);
  // A mono buffer is an invalid shape for the wrapper: the callback is missed.
  pulp::audio::Buffer<float> source(1, block), destination(1, block);
  auto view = destination.view();
  host->process(view, std::as_const(source).view());
  check(quad.captureFinished(), "an unprocessable callback during recording must end the capture");
  // The next callbacks must not let any armed lane window record: every lane is told to take nothing.
  (void)run(*host, 3, 141);
  bool stopped = true;
  for (std::size_t i = 0; i < lanes; ++i) stopped = stopped && quad.lane(i).captureEntryStamp() == t3k::QuadProcessor::stopStamp;
  check(stopped, "after the outer recording ended, every lane carries the stop stamp");
  {
    // What the stop stamp does to an armed window: the callback is refused, a real one is taken.
    t3k::a2::CallbackWindow window;
    check(window.arm(1, 48000, 64), "arm a lane window");
    int hooked = 0;
    std::unique_ptr<t3k::a2::CallbackWindow::Window> taken;
    windowHook = [&] { ++hooked; taken = window.take(true); };
    // The stop stamp's reading is refused before the writer holds the window: the hook, which sits after that
    // point, is never reached, so a control thread's take() can never find the window busy and return nothing.
    check(!window.begin([]() noexcept { return std::uint64_t{0}; }) && hooked == 0,
          "the stop stamp's reading is refused before the window is held");
    windowHook = nullptr;
    const auto whole = window.take(true);
    check(whole && whole->count == 0, "the armed window is still collectable after a stop-stamp callback");
    check(window.arm(1, 48000, 64), "and it can be armed again");
    hooked = 0;
    windowHook = [&] { ++hooked; };
    check(static_cast<bool>(window.begin([]() noexcept { return std::uint64_t{5}; })) && hooked == 1,
          "the hook sits where a real reading holds the window (so the control above is meaningful)");
    windowHook = nullptr;
    check(!window.begin([]() noexcept { return std::uint64_t{0}; }), "the stop stamp's reading is refused by an armed window");
    check(static_cast<bool>(window.begin([]() noexcept { return std::uint64_t{5}; })), "a real reading is taken");
  }
  const auto result = quad.takeCapture();
  (void)run(*host, 1, 150);
  bool inhibited = true;
  for (std::size_t i = 0; i < lanes; ++i) inhibited = inhibited && quad.lane(i).captureEntryStamp() == t3k::QuadProcessor::stopStamp;
  check(inhibited, "taking the capture keeps idle wrapped lanes inhibited");
  check(result && result->missedCallbacks == 1 && !result->complete, "the missed callback is counted and forces incomplete");
  if (!result) return;
  bool whole = result->entries.size() >= 100;
  for (std::size_t j = 0; j < 100 && j < result->entries.size(); ++j)
    whole = whole && result->entries[j].exitSteadyNs >= result->entries[j].steadyNs && result->entries[j].exitSteadyNs != 0;
  check(whole, "every row recorded before the miss has its exit stamp");
}

// Rows and outer callbacks that disagree in number are flagged, never indexed past the shorter.
void checkMismatchedCounts() {
  using Q = t3k::QuadProcessor;
  for (const std::size_t entries : {std::size_t{0}, std::size_t{1}, std::size_t{100}, std::size_t{511}}) {
    auto result = syntheticResult();
    result.entries.resize(entries);
    Q::evaluate(result);
    check(!result.complete && !result.windowsAligned, "fewer outer callbacks than rows must be incomplete");
    bool named = false;
    for (const auto& reason : result.reasons) named = named || has(reason, "outer callbacks were observed");
    check(named || entries == 0, "a count mismatch must be named");
  }
  auto longer = syntheticResult();
  longer.entries.resize(600);
  Q::evaluate(longer);
  check(!longer.complete, "more outer callbacks than rows must be incomplete");
  auto rowsShort = syntheticResult();
  for (auto& lane : rowsShort.lanes) lane.capture->timing->count = 100;
  Q::evaluate(rowsShort);
  check(!rowsShort.complete, "fewer rows than callbacks must be incomplete");
}

// A real capture on a processor whose heard lane is 2 records it, and its evidence pins lane 2's output.
void checkHeardLaneCapture() {
  block = 64;
  Host host(createQuadHeardTwo);
  auto& quad = quadOf(host);
  host.release();
  host.prepare(rate, 4096, 2, 2);
  (void)run(host, 40);
  const std::size_t frames = t3k::A2LaneAudioRecorder::maximumCallbacks * 128 + 3;
  check(quad.heardLane() == 2 && quad.setCaptureFixture(toneFixture(frames, 0), toneFixture(frames, 1), std::string(64, 'a')) &&
            quad.prepareCapture() && quad.armAudioCapture(1),
        "arm a capture on a processor whose heard lane is 2");
  (void)run(host, 512, 40);
  auto result = quad.takeCapture();
  check(result && result->heardLane == 2, "a real capture records the lane actually copied to the device");
  if (!result) return;
  const auto directory = std::filesystem::path("quad-heard2-real");
  std::filesystem::remove_all(directory);
  check(t3k::QuadProcessor::writeEvidence(*result, directory).has_value(), "evidence written for the heard-lane capture");
  check(has(readAll(directory / "lane-evidence.json"), "\"heard_lane_index\": 2,") && has(readAll(directory / "lane-evidence.json"), "\"launch_heard_lane_index\": 2,"), "the real manifest names lane 2");
  block = 128;
}

// The fixture a capture reports is frozen at preparation: a replacement cannot rename its samples.
void checkFixtureFreeze() {
  block = 64;
  const std::size_t frames = t3k::A2LaneAudioRecorder::maximumCallbacks * 128 + 3;
  const auto shaA = std::string(64, 'a'), shaB = std::string(64, 'b');
  auto host = makeQuad();
  auto& quad = quadOf(*host);
  host->release();
  host->prepare(rate, 4096, 2, 2);
  (void)run(*host, 40);
  // Replaced after preparation: the prepared recorder is retired, so nothing is armed against fixture A under B's name.
  check(quad.setCaptureFixture(toneFixture(frames, 0), toneFixture(frames, 1), shaA) && quad.prepareCapture(), "prepare against fixture A");
  check(quad.setCaptureFixture(toneFixture(frames + 1000, 1), toneFixture(frames + 1000, 0), shaB), "a fixture may be replaced while idle");
  check(!quad.armAudioCapture(1), "replacing the fixture after preparation must retire the preparation");
  check(quad.prepareCapture() && quad.armAudioCapture(1), "preparing again binds the new fixture");
  (void)run(*host, 512, 40);
  check(quad.captureFinished(), "finished");
  // Replaced after completion, before the result is taken: refused, so A's samples can never carry B's digest.
  check(!quad.setCaptureFixture(toneFixture(frames, 0), toneFixture(frames, 1), shaA), "a finished capture's fixture cannot be replaced before it is taken");
  const auto result = quad.takeCapture();
  check(result && result->fixtureSha256 == shaB && result->fixtureFrames == frames + 1000,
        "the result carries the frozen sha and length of the fixture it was prepared with");
  // After it is taken, a replacement is allowed and does not touch the result already held.
  check(quad.setCaptureFixture(toneFixture(frames, 0), toneFixture(frames, 1), shaA), "replace after completion and take");
  check(result && result->fixtureSha256 == shaB, "the taken result keeps its own frozen provenance");
  check(!quad.armAudioCapture(1), "and the recorder is not armed for a fixture that was not prepared");
  block = 128;
}

// A control thread collecting an armed window while the audio thread keeps offering stop-stamp readings must
// always get the window, never find it busy.
void checkConcurrentCollectionAgainstStopStamp() {
  t3k::a2::CallbackWindow window;
  std::atomic<bool> stop{false};
  std::thread audio([&] {
    while (!stop.load(std::memory_order_relaxed)) (void)window.begin([]() noexcept { return std::uint64_t{0}; });
  });
  std::size_t empty = 0;
  for (int i = 0; i < 20000; ++i) {
    if (!window.arm(1, 48000, 64)) { ++empty; continue; }
    if (!window.take(true)) ++empty;  // The window is armed and nothing has written: it must be there.
  }
  stop.store(true);
  audio.join();
  check(empty == 0, "20000 concurrent collections all found their window (none busy or stale): " + std::to_string(empty));
}

// A lane whose window is busy during an arm rollback is retried, and never left behind while arm reports idle.
void checkRollbackWithBusyLane() {
  using Q = t3k::QuadProcessor;
  int calls[4] = {0, 0, 0, 0};
  // Lane 1 is busy for three tries (its writer is mid-callback), then lets go.
  int pauses = 0;
  const auto mask = Q::retireWindows(0b0111, [&](std::size_t lane) { return ++calls[lane] > (lane == 1 ? 3 : 0); }, [&] { ++pauses; }, 10);
  check(mask == 0 && calls[1] == 4 && calls[0] == 1 && calls[2] == 1, "a busy window is retried until its writer releases it");
  // The bound is one total budget of rounds, however many lanes are stuck.
  int tries = 0;
  pauses = 0;
  const auto stuck = Q::retireWindows(0b1111, [&](std::size_t) { ++tries; return false; }, [&] { ++pauses; }, 5);
  check(stuck == 0b1111 && tries == 20 && pauses == 4, "four stuck lanes share one budget of rounds, not one each");
  // And an arm that finds a lane still held refuses, says why, and arms nothing.
  auto host = makeQuad();
  auto& quad = quadOf(*host);
  block = 64;
  host->release();
  host->prepare(rate, 4096, 2, 2);
  (void)run(*host, 40);
  const std::size_t frames = t3k::A2LaneAudioRecorder::maximumCallbacks * 128 + 3;
  check(quad.setCaptureFixture(toneFixture(frames, 0), toneFixture(frames, 1), std::string(64, 'a')) && quad.prepareCapture(),
        "prepare for the held-lane arm");
  quad.holdLaneForTest(0b0010);
  check(!quad.armAudioCapture(1) && !quad.captureActive() && has(quad.lastRefusal(), "still holds a recording"),
        "arm must refuse while a lane still holds a recording, and leave nothing armed");
  check(quad.pendingRollback() == 0b0010, "the held lane stays pending until it is collected");
  quad.holdLaneForTest(0);
  check(quad.armAudioCapture(1) && quad.captureActive(), "once nothing is held, arm works");
  block = 128;
}

// A partial arm through the real arm(): lane 0 arms and its writer is mid-callback, lane 1 refuses. The rollback must
// wait for the writer, leave no lane holding a recording, and leave the processor able to arm again.
void checkPartialArmRollbackThroughArm() {
  block = 64;
  auto host = makeQuad(true, true);
  auto& quad = quadOf(*host);
  host->release();
  host->prepare(rate, 4096, 2, 2);
  (void)run(*host, 40);
  const std::size_t frames = t3k::A2LaneAudioRecorder::maximumCallbacks * 128 + 3;
  check(quad.setCaptureFixture(toneFixture(frames, 0), toneFixture(frames, 1), std::string(64, 'a')) && quad.prepareCapture(),
        "prepare for the injected partial arm");
  t3k::a2::CallbackWindow window;  // Stands in for lane 0's window.
  std::unique_ptr<t3k::a2::CallbackWindow::Writer> writer;
  int takes = 0;
  quad.armLaneHook = [&](std::size_t lane, std::uint64_t earliest) {
    if (lane != 0) return false;  // Lane 1 refuses after lane 0 armed.
    if (!window.arm(earliest, 48000, 64)) return false;
    writer.reset(new t3k::a2::CallbackWindow::Writer(window.begin([]() noexcept { return std::uint64_t{42}; })));
    return static_cast<bool>(*writer);  // The audio thread is now mid-write in lane 0.
  };
  quad.takeLaneHook = [&](std::size_t lane) {
    if (lane != 0) return true;
    if (++takes == 4) writer.reset();  // The writer lets go on the fourth try.
    return static_cast<bool>(window.take(true));
  };
  check(!quad.armCapture(1), "the partial arm is refused");
  check(takes == 4, "the rollback waited for the busy writer: took " + std::to_string(takes) + " times");
  check(window.idle() && quad.pendingRollback() == 0, "no lane is left holding a recording after the refusal");
  // The failure is gone: a later arm, with every lane willing, can go ahead.
  quad.armLaneHook = [](std::size_t, std::uint64_t) { return true; };
  check(quad.armCapture(1) && quad.captureActive(), "after the rolled-back arm, the next arm succeeds");
  quad.armLaneHook = nullptr;
  quad.takeLaneHook = nullptr;
  block = 128;
}

// Dispatch a real wrapper callback between each simulated GPU window arm.
void checkCallbacksDuringArm() {
  block = 64;
  auto host = makeQuad(true, true);
  auto& quad = quadOf(*host);
  (void)run(*host, 40);
  const auto frames = t3k::A2LaneAudioRecorder::maximumCallbacks * 128 + 3;
  check(quad.setCaptureFixture(toneFixture(frames, 0), toneFixture(frames, 1)) && quad.prepareCapture(),
        "prepare for callbacks interleaved with lane arms");
  std::array<t3k::a2::CallbackWindow, lanes> windows;
  const auto begin = [&](std::size_t lane) {
    return windows[lane].begin([&, lane]() noexcept {
      // The same clock selection as Processor::process: zero means its own clock.
      const auto stamp = quad.lane(lane).captureEntryStamp();
      return stamp == t3k::QuadProcessor::stopStamp ? std::uint64_t{0} : stamp ? stamp : std::uint64_t{1000};
    });
  };
  quad.armLaneHook = [&](std::size_t lane, std::uint64_t earliest) {
    if (!windows[lane].arm(earliest, rate, block)) return false;
    (void)run(*host, 1, 40 + lane);
    for (std::size_t armed = 0; armed <= lane; ++armed) {
      check(quad.lane(armed).captureEntryStamp() == t3k::QuadProcessor::stopStamp,
            "callbacks during lane arming must keep the shared stop stamp");
      check(!begin(armed), "no lane window may record before the wrapper commits its armed state");
    }
    return true;
  };
  check(quad.armCapture(1), "an immediate shared capture can arm all lanes");
  (void)run(*host, 1, 44);
  const auto shared = quad.lane(0).captureEntryStamp();
  for (std::size_t lane = 0; lane < lanes; ++lane) {
    check(shared > t3k::QuadProcessor::stopStamp && quad.lane(lane).captureEntryStamp() == shared && bool(begin(lane)),
          "all lanes start on the first shared callback after arming completes");
    const auto window = windows[lane].take(true);
    check(window && window->count == 1, "each lane records exactly the one outer capture callback");
  }
  quad.armLaneHook = nullptr;
  block = 128;
}

// A rollback that timed out leaves a lane marked held. Release and prepare cancel every window with audio stopped,
// so the mark must go, or every later arm would refuse forever.
void checkStaleRollbackMarkClearsAtLifecycleBoundaries() {
  block = 64;
  for (const bool viaRelease : {true, false}) {
    auto host = makeQuad();
    auto& quad = quadOf(*host);
    host->release();
    host->prepare(rate, 4096, 2, 2);
    (void)run(*host, 40);
    const std::size_t frames = t3k::A2LaneAudioRecorder::maximumCallbacks * 128 + 3;
    check(quad.setCaptureFixture(toneFixture(frames, 0), toneFixture(frames, 1), std::string(64, 'a')) && quad.prepareCapture(),
          "prepare before the stale mark");
    quad.holdLaneForTest(0b0001);
    check(!quad.armAudioCapture(1) && quad.pendingRollback() == 0b0001, "a held lane blocks arm");
    if (viaRelease) {
      host->release();
      check(quad.pendingRollback() == 0, "release() itself clears the stale mark, before any prepare");
    }
    host->prepare(rate, 4096, 2, 2);
    check(quad.pendingRollback() == 0, "the stale mark is cleared once the lanes cancelled their windows");
    (void)run(*host, 40);
    check(quad.setCaptureFixture(toneFixture(frames, 0), toneFixture(frames, 1), std::string(64, 'a')) && quad.prepareCapture() &&
              quad.armAudioCapture(1),
          "after the lifecycle boundary, arm works again");
  }
  block = 128;
}

// A finished capture that has not been taken is the only copy of its recording: preparing must not erase it.
void checkPrepareRefusedWhileFinishedCaptureIsUntaken() {
  block = 64;
  auto host = makeQuad();
  auto& quad = quadOf(*host);
  host->release();
  host->prepare(rate, 4096, 2, 2);
  (void)run(*host, 40);
  const std::size_t frames = t3k::A2LaneAudioRecorder::maximumCallbacks * 128 + 3;
  check(quad.setCaptureFixture(toneFixture(frames, 0), toneFixture(frames, 1), std::string(64, 'a')) && quad.prepareCapture() &&
            quad.armAudioCapture(1),
        "arm a capture to finish");
  (void)run(*host, 512, 40);
  check(quad.captureFinished(), "the capture finished");
  check(!quad.prepareCapture() && has(quad.lastRefusal(), "not been taken"), "prepareCapture must refuse while the finished capture is untaken");
  const auto result = quad.takeCapture();
  check(result && result->callbacks == 512 && result->recorderValid && result->lanes[0].input.size() == 512 * 64 * 2,
        "the recording is still whole and collectable after the refused prepare");
  check(quad.prepareCapture() && quad.armAudioCapture(1), "after collection, prepare and re-arm work");
  block = 128;
}

// A callback whose lanes cannot be dispatched ends the capture at once, as missed and incomplete.
void checkDispatchFailureEndsCapture() {
  block = 64;
  auto host = makeQuad();
  auto& quad = quadOf(*host);
  host->release();
  host->prepare(rate, 64, 2, 2);  // The lanes hold 64 frames at most.
  (void)run(*host, 40);
  const std::size_t frames = t3k::A2LaneAudioRecorder::maximumCallbacks * 128 + 3;
  check(quad.setCaptureFixture(toneFixture(frames, 0), toneFixture(frames, 1), std::string(64, 'a')) && quad.prepareCapture() &&
            quad.armAudioCapture(1),
        "arm for the dispatch failure path");
  (void)run(*host, 30, 40);
  block = 4096;  // Larger than anything the lanes were prepared for.
  (void)run(*host, 1, 70);
  block = 64;
  check(quad.captureFinished(), "a failed dispatch during recording must end the capture at that callback");
  const auto result = quad.takeCapture();
  check(result && result->missedCallbacks == 1 && !result->complete && result->callbacks < 512,
        "it is counted as missed, incomplete and short of capacity");
  block = 128;
}

void writeFixtureWav(const std::filesystem::path& path, std::size_t frames) {
  const auto left = toneFixture(frames, 0), right = toneFixture(frames, 1);
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  const auto put32 = [&](std::uint32_t v) { file.write(reinterpret_cast<const char*>(&v), 4); };
  const auto put16 = [&](std::uint16_t v) { file.write(reinterpret_cast<const char*>(&v), 2); };
  file.write("RIFF", 4);
  put32(static_cast<std::uint32_t>(36 + frames * 4));
  file.write("WAVEfmt ", 8);
  put32(16); put16(1); put16(2); put32(rate); put32(rate * 4); put16(4); put16(16);
  file.write("data", 4);
  put32(static_cast<std::uint32_t>(frames * 4));
  for (std::size_t n = 0; n < frames; ++n) {
    put16(static_cast<std::uint16_t>(static_cast<std::int16_t>(left[n] * 32767.0f)));
    put16(static_cast<std::uint16_t>(static_cast<std::int16_t>(right[n] * 32767.0f)));
  }
}

// The worker belongs to the processor: it finishes a capture, and shutdown while it records is clean.
void checkWorkerLifetime() {
  const auto directory = std::filesystem::path("quad-worker-test");
  std::filesystem::remove_all(directory);
  std::filesystem::create_directories(directory);
  const auto fixture = directory / "fixture.wav";
  writeFixtureWav(fixture, 512 * 64 + 16);
  block = 64;
  const auto configure = [&](t3k::QuadProcessor& quad, const char* sha) {
    t3k::QuadProcessor::Qualification qualification;
    qualification.fixture = fixture;
    qualification.evidence = directory / "evidence";
    qualification.requiredSha256 = sha;
    qualification.warmupSeconds = 0;
    qualification.audioOnly = true;
    quad.configureQualification(std::move(qualification));
  };
  const auto drive = [&](Host& host, std::size_t blocks, auto&& stop) {
    std::size_t index = 0;
    while (index < blocks && !stop()) {
      (void)run(host, 1, index++);
      std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
  };
  // 1. A wrong required digest is refused, and the lanes keep playing.
  {
    Host host(createQuad);
    auto& quad = quadOf(host);
    configure(quad, std::string(64, 'f').c_str());
    host.prepare(rate, 4096, 2, 2);
    drive(host, 2000, [&] { return has(quad.qualificationStatus(), "not the one required"); });
    host.release();
    check(has(quad.qualificationStatus(), "not the one required"), "a fixture with another SHA-256 must be refused");
  }
  // 2. Shutdown while the capture is recording must not hang, crash or leave anything armed.
  {
    Host host(createQuad);
    auto& quad = quadOf(host);
    configure(quad, "");
    host.prepare(rate, 4096, 2, 2);
    // Not the status line: the worker says "recording" while still in its arm delay. Wait for the audio thread.
    drive(host, 20000, [&] { return quad.captureRecording(); });
    check(quad.captureRecording(), "the audio thread must really be recording before shutdown");
    (void)run(host, 20);
    check(quad.captureRecording() && !quad.captureFinished(), "still recording, not finished, when shutdown begins");
    host.release();  // joins the worker while it records
    check(!quad.captureActive() && !quad.ready(), "release must stop a capture in progress");
    host.prepare(rate, 4096, 2, 2);  // and the lanes can be prepared again
    check(quad.ready(), "the lanes must prepare again after a capture was cut short");
  }  // and destruction joins again
  // 3. Destruction without release while recording.
  {
    auto host = std::make_unique<Host>(createQuad);
    auto& quad = quadOf(*host);
    configure(quad, "");
    host->prepare(rate, 4096, 2, 2);
    drive(*host, 20000, [&] { return quad.captureRecording(); });
    check(quad.captureRecording(), "the audio thread must really be recording before destruction");
    host.reset();
  }
  // 4. A full audio-only run ends, writes the evidence, and says it is not complete.
  {
    Host host(createQuad);
    auto& quad = quadOf(host);
    configure(quad, "");
    host.prepare(rate, 4096, 2, 2);
    drive(host, 6000, [&] {
      const auto status = quad.qualificationStatus();
      return has(status, "INCOMPLETE") || has(status, "refused") || has(status, "could not");
    });
    host.release();
    check(has(quad.qualificationStatus(), "INCOMPLETE, evidence at"), "a finished capture must report where its evidence is: " + quad.qualificationStatus());
    const auto json = readAll(directory / "evidence" / "lane-evidence.json");
    check(has(json, "\"fixture_sha256\": \"") && !has(json, "\"fixture_sha256\": \"\"") && has(json, "\"complete\": false"),
          "the worker's evidence carries the fixture digest and is not complete");
    host.prepare(rate, 4096, 2, 2);
    drive(host, 12000, [&] { return has(quad.qualificationStatus(), "could not write the evidence"); });
    host.release();
    check(has(quad.qualificationStatus(), "could not write the evidence"),
          "an audio restart must refuse to overwrite the previous capture");
    check(readAll(directory / "evidence" / "lane-evidence.json") == json,
          "the previous capture survives a full release/prepare/record cycle");
  }
  block = 128;
  std::filesystem::remove_all(directory);
}

// Exercise the real worker and four processors with different device samples.
// Silence at the shared dispatch boundary keeps both CPU and GPU history private;
// this replay is CPU evidence, not a successful GPU qualification receipt.
void checkQualificationInputIsolation() {
  const auto directory = std::filesystem::path("quad-input-isolation-test");
  std::filesystem::remove_all(directory);
  std::filesystem::create_directories(directory);
  const auto fixture = directory / "fixture.wav";
  writeFixtureWav(fixture, 512 * 64 + 16);
  block = 64;
  std::array<std::string, lanes> previous;
  for (std::size_t attempt = 0; attempt < 2; ++attempt) {
    Host host(createQuad);
    auto& quad = quadOf(host);
    const auto models = laneModels();
    for (std::size_t i = 0; i < lanes; ++i) {
      seed(quad.lane(i), models[i], i % 2 == 1);
      quad.lane(i).setMetering(true);
    }
    t3k::QuadProcessor::Qualification qualification;
    qualification.fixture = fixture;
    qualification.evidence = directory / std::to_string(attempt);
    qualification.warmupSeconds = 0;
    qualification.audioOnly = true;
    quad.configureQualification(qualification);
    host.prepare(rate, 4096, 2, 2);
    const auto pre = run(host, 16, attempt * 10000);
    for (const auto& values : pre.lane)
      check(std::all_of(values.begin(), values.end(), [](float x) { return x == 0; }),
            "every qualification lane must receive silence from its first callback");
    bool rejected = false;
    try { quad.configureQualification({}); } catch (const std::logic_error&) { rejected = true; }
    check(rejected, "qualification cannot be disabled after preparation");
    for (std::size_t index = 16; index < 12000; ++index) {
      (void)run(host, 1, attempt * 10000 + index);
      std::this_thread::sleep_for(std::chrono::microseconds(500));
      if (has(quad.qualificationStatus(), "evidence at")) break;
    }
    check(has(quad.qualificationStatus(), "INCOMPLETE, evidence at"), "isolation replay must finish its audio-only capture");
    for (std::size_t i = 0; i < lanes; ++i) {
      const auto payload = readAll(qualification.evidence / ("lane-" + std::to_string(i) + "-output.f32le"));
      check(!payload.empty(), "isolation replay must record each lane output");
      if (attempt) check(payload == previous[i], "changing device input must not change any recorded lane output");
      previous[i] = payload;
    }
    // Read the actual input meter, not the output: legitimate fixture tails
    // can persist after recording ends even though device input is excluded.
    for (std::size_t i = 0; i < lanes; ++i) (void)quad.lane(i).takeMeterPeaks();
    (void)run(host, 32, attempt * 20000);
    for (std::size_t i = 0; i < lanes; ++i)
      check(quad.lane(i).takeMeterPeaks().input == 0,
            "qualification must keep device input out after the capture ends");
    host.release();
    rejected = false;
    try { quad.configureQualification({}); } catch (const std::logic_error&) { rejected = true; }
    check(rejected, "release cannot unlock qualification configuration");
    host.prepare(rate, 4096, 2, 2);
    const auto restarted = run(host, 16, attempt * 20000 + 3000);
    for (const auto& values : restarted.lane)
      check(std::all_of(values.begin(), values.end(), [](float x) { return x == 0; }),
            "qualification isolation survives release and reprepare");
    host.release();
  }
  // A processor that already handled device audio cannot acquire a qualification
  // label later, even after release: its model/GPU history was not isolated.
  auto ordinary = makeQuad();
  (void)run(*ordinary, 2);
  auto& unisolated = quadOf(*ordinary);
  const auto frames = t3k::A2LaneAudioRecorder::maximumCallbacks * 128 + 3;
  check(unisolated.setCaptureFixture(toneFixture(frames, 0), toneFixture(frames, 1)) && unisolated.prepareCapture(),
        "manual capture is prepared after live device callbacks");
  int armedLanes = 0;
  unisolated.armLaneHook = [&](std::size_t, std::uint64_t) { ++armedLanes; return true; };
  check(!unisolated.armCapture(1) && !unisolated.captureActive() && has(unisolated.lastRefusal(), "isolation"),
        "production GPU arm must reject a processor with prior live device history");
  check(armedLanes == 0, "unisolated production capture must be refused before arming any GPU lane");
  unisolated.armLaneHook = nullptr;
  ordinary->release();
  bool rejected = false;
  t3k::QuadProcessor::Qualification qualification;
  qualification.fixture = fixture;
  try { quadOf(*ordinary).configureQualification(qualification); }
  catch (const std::logic_error&) { rejected = true; }
  check(rejected, "late qualification must reject pre-existing device audio history");
  block = 128;
  std::filesystem::remove_all(directory);
}

// A Standalone device may deliver one channel, or be configured with none. Qualification ignores device input, so
// it must still prepare, start its worker and record every callback; the input shape must not be refused before
// silence replaces it.
void checkQualificationDeviceInputShapes() {
  struct Shape { int prepared; int supplied; };
  for (const Shape shape : {Shape{2, 1}, Shape{1, 1}, Shape{0, 0}, Shape{1, 0}}) {
    const auto label = std::string("prepared ") + std::to_string(shape.prepared) + " supplied " + std::to_string(shape.supplied);
    const auto directory = std::filesystem::path("quad-mono-input-test") / (std::to_string(shape.prepared) + std::to_string(shape.supplied));
    std::filesystem::remove_all(directory);
    std::filesystem::create_directories(directory);
    const auto fixture = directory / "fixture.wav";
    writeFixtureWav(fixture, 512 * 64 + 16);
    block = 64;
    Host host(createQuad);
    auto& quad = quadOf(host);
    const auto models = laneModels();
    for (std::size_t i = 0; i < lanes; ++i) seed(quad.lane(i), models[i], i % 2 == 1);
    t3k::QuadProcessor::Qualification qualification;
    qualification.fixture = fixture;
    qualification.evidence = directory / "evidence";
    qualification.warmupSeconds = 0;
    qualification.audioOnly = true;
    quad.configureQualification(qualification);
    host.prepare(rate, 4096, shape.prepared, 2);
    bool finished = false;
    for (std::size_t index = 0; index < 12000 && !finished; ++index) {
      pulp::audio::Buffer<float> source(shape.supplied, block), destination(2, block);
      for (int channel = 0; channel < shape.supplied; ++channel)
        for (std::size_t frame = 0; frame < block; ++frame) source.channel(channel)[frame] = 0.3f;
      auto view = destination.view();
      host.process(view, std::as_const(source).view());
      std::this_thread::sleep_for(std::chrono::microseconds(500));
      finished = has(quad.qualificationStatus(), "evidence at");
    }
    check(finished, label + ": the qualification capture must finish");
    const auto manifest = readAll(qualification.evidence / "lane-evidence.json");
    check(has(manifest, "\"recorder_valid\": true"), label + ": the recorder must stay valid");
    check(!has(manifest, "invalid, missing or misordered callback"), label + ": no callback may be missed");
    for (std::size_t i = 0; i < lanes; ++i)
      check(!readAll(qualification.evidence / ("lane-" + std::to_string(i) + "-output.f32le")).empty(),
            label + ": each lane output must be recorded");
    host.release();
  }
}

void checkBufferedWriteFailure() {
  struct BufferedFile {
    bool good, failOnClose;
    int closes = 0;
    void close() { ++closes; if (failOnClose) good = false; }
    explicit operator bool() const { return good; }
  };
  for (const auto state : {std::pair{true, false}, std::pair{true, true}, std::pair{false, false}}) {
    BufferedFile file{state.first, state.second};
    const bool written = t3k::detail::finishEvidenceFile(file);
    check(file.closes == 1, "evidence success must be decided after closing the stream");
    check(written == (state.first && !state.second), "buffered close failures must not report successful evidence writes");
  }
}

void checkPersistence() {
  using t3k::parseLaunch;
  const std::vector<std::string_view> ordinary{"--model", "a.nam"};
  const std::vector<std::string_view> quad{"--a2-lanes", "4"};
  check(parseLaunch({}).persistsPluginState() && parseLaunch(ordinary).persistsPluginState() &&
            parseLaunch({"--a2-lanes", "1"}).persistsPluginState(),
        "the ordinary Standalone keeps restoring and saving its plug-in state");
  check(!parseLaunch(quad).persistsPluginState(), "four-lane mode must neither restore nor save plug-in state");
}

std::string fileSha(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  const std::string bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
  return pulp::runtime::sha256_hex(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size());
}

// The real loader: one read into one buffer, hashed and decoded from that buffer.
void checkFixtureLoader() {
  const auto directory = std::filesystem::path("quad-loader-test");
  std::filesystem::remove_all(directory);
  std::filesystem::create_directories(directory);
  const auto a = directory / "a.wav", b = directory / "b.wav";
  writeFixtureWav(a, 2000);
  const auto shaA = fileSha(a);
  const auto rateU = static_cast<std::uint32_t>(rate);
  {
    const auto loaded = t3k::loadFixtureFile(a, rateU, shaA);
    check(loaded.ok() && loaded.left.size() == 2000 && loaded.right.size() == 2000 && loaded.sha256 == shaA,
          "a stereo WAV at the device rate with the right pin must load: " + loaded.error);
    const auto expected = toneFixture(2000, 1);
    check(std::abs(loaded.right[700] - expected[700]) < 1e-3f, "the right channel must hold the right samples");
    check(t3k::loadFixtureFile(a, rateU).ok(), "an unpinned load must also succeed");
  }
  check(!t3k::loadFixtureFile(a, rateU, std::string(64, '0')).ok(), "a wrong pin must be refused");
  check(!t3k::loadFixtureFile(a, rateU * 2, shaA).ok(), "a fixture at another rate than the device must be refused");
  check(!t3k::loadFixtureFile(directory / "missing.wav", rateU, shaA).ok(), "a missing file must be refused");
  {
    // Truncated: the header promises more data than the file holds.
    std::ifstream in(a, std::ios::binary);
    std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const auto cut = directory / "cut.wav";
    std::ofstream(cut, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size() - 1000));
    check(!t3k::loadFixtureFile(cut, rateU).ok(), "a truncated file must be refused");
    // Mono: same header with one channel.
    bytes[22] = 1;
    const auto mono = directory / "mono.wav";
    std::ofstream(mono, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    check(!t3k::loadFixtureFile(mono, rateU).ok(), "a mono file must be refused");
  }
  {
    // The pin names file A's bytes. B replaces it before the load; B's bytes must not be played.
    writeFixtureWav(b, 2400);
    std::filesystem::copy_file(b, a, std::filesystem::copy_options::overwrite_existing);
    const auto loaded = t3k::loadFixtureFile(a, rateU, shaA);
    check(!loaded.ok() && loaded.left.empty(), "a file replaced between pin and load must be refused");
    check(t3k::loadFixtureFile(a, rateU, fileSha(b)).ok(), "the replacement loads only against its own digest");
  }
}

}  // namespace

int main() {
  try {
    // Every fixed evidence name below is scoped to a directory this invocation
    // exclusively created. Never remove or overwrite paths in the caller's CWD.
    struct Workspace {
      std::filesystem::path caller = std::filesystem::current_path();
      std::filesystem::path owned = caller / ("quad-test-run-" + std::to_string(t3k::currentProcessId()) + "-" +
          std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
      Workspace() {
        if (!std::filesystem::create_directory(owned))
          throw std::runtime_error("could not create an exclusive quad test directory");
        std::filesystem::current_path(owned);
        std::cout << "quad test artifacts: " << owned.string() << '\n';
      }
      ~Workspace() {
        std::error_code ignored;
        std::filesystem::current_path(caller, ignored);
        // Retain the producer output for the independent Python checker.
      }
    } workspace;
    const auto section = [](const char* name, void (*fn)()) {
      const auto before = checks, failed = failures;
      fn();
      std::cout << (failures == failed ? "ok   " : "FAIL ") << name << " (" << checks - before << " checks)\n";
    };
    section("launch", checkLaunch);
    section("identity", checkIdentity);
    section("isolation", checkIsolation);
    section("state-isolation", checkStateIsolation);
    section("reset", checkReset);
    section("capture", checkCapture);
    section("refusals", checkRefusals);
    section("raw-rows-and-completeness", checkRawRowsAndCompleteness);
    section("worker-lifetime-while-recording", checkWorkerLifetime);
    section("qualification-input-isolation", checkQualificationInputIsolation);
    section("qualification-device-input-shapes", checkQualificationDeviceInputShapes);
    section("buffered-write-failure", checkBufferedWriteFailure);
    section("persistence", checkPersistence);
    section("fixture-loader", checkFixtureLoader);
    section("pacing-at-other-rates", checkPacingAtOtherRates);
    section("missed-callback-path", checkMissedCallbackPath);
    section("mismatched-counts", checkMismatchedCounts);
    section("heard-lane-capture", checkHeardLaneCapture);
    section("fixture-freeze", checkFixtureFreeze);
    section("dispatch-failure-ends-capture", checkDispatchFailureEndsCapture);
    section("rollback-with-busy-lane", checkRollbackWithBusyLane);
    section("partial-arm-rollback-through-arm", checkPartialArmRollbackThroughArm);
    section("callbacks-during-arm", checkCallbacksDuringArm);
    section("prepare-refused-while-finished-untaken", checkPrepareRefusedWhileFinishedCaptureIsUntaken);
    section("stale-rollback-mark-lifecycle", checkStaleRollbackMarkClearsAtLifecycleBoundaries);
    section("concurrent-collection-vs-stop-stamp", checkConcurrentCollectionAgainstStopStamp);
  } catch (const std::exception& error) {
    std::cerr << "FAIL: " << error.what() << '\n';
    return 1;
  }
  if (failures) {
    std::cerr << failures << " check(s) failed\n";
    return 1;
  }
  std::cout << "quad processor tests passed\n";
  return 0;
}
