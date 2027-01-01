#include "Processor.hpp"
#include "QuadLaunch.hpp"
#include "QuadProcessor.hpp"
#include "UpstreamSource.hpp"
#include <pulp/audio/audio_file.hpp>
#include <pulp/runtime/crypto.hpp>
#include <pulp/format/standalone.hpp>

#include <atomic>
#include <chrono>
#include <fstream>
#include <iterator>
#include <iostream>
#include <string_view>
#include <thread>
#include <vector>

namespace {

t3k::LaunchOptions launch;
t3k::QuadProcessor* quad = nullptr;  // Owned by the app. Valid while the app runs.
std::atomic<bool> quitting{false};

bool pause(std::chrono::duration<double> time) {
  const auto end = std::chrono::steady_clock::now() + time;
  while (!quitting.load() && std::chrono::steady_clock::now() < end)
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  return !quitting.load();
}

void startupLane(t3k::Processor& processor, const std::filesystem::path& model,
                 const std::filesystem::path& cabinet) {
  if (!model.empty()) processor.loadModel(model);
  if (!cabinet.empty()) processor.loadCabinet(cabinet);
}

std::unique_ptr<pulp::format::Processor> createStandalone() {
  if (!launch.quad()) {
    auto processor = std::make_unique<t3k::Processor>();
    startupLane(*processor, launch.model, launch.cabinet);
    return processor;
  }
  auto processor = std::make_unique<t3k::QuadProcessor>(t3k::QuadProcessor::Options{launch.heardLane});
  for (std::size_t lane = 0; lane < t3k::QuadProcessor::laneCount; ++lane) {
    startupLane(processor->lane(lane), launch.laneModel[lane].empty() ? launch.model : launch.laneModel[lane],
                launch.laneCabinet[lane].empty() ? launch.cabinet : launch.laneCabinet[lane]);
    if (launch.fullTier && !processor->selectTier(lane, *launch.fullTier))
      std::cerr << "TONE3000 lane " << lane << ": no A2 tier choice to select\n";
  }
  if (launch.gpu) processor->setGpuRequested(*launch.gpu);
  quad = processor.get();
  return processor;
}

// Explicit qualification only. After a warmup, record all four lanes for the
// same window from the same callbacks and write the evidence. It reports what
// it saw, including an incomplete or misaligned window, and never retries.
void qualificationCapture() {
  using namespace std::chrono;
  // Hash the exact bytes that are decoded, from one read, so the evidence names what was loaded.
  std::string fixtureSha;
  {
    std::ifstream file(launch.fixture, std::ios::binary);
    const std::vector<char> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    if (!file.eof() || bytes.empty()) {
      std::cerr << "TONE3000 lane capture: cannot read the fixture\n";
      return;
    }
    fixtureSha = pulp::runtime::sha256_hex(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size());
  }
  if (!launch.fixtureSha256.empty() && launch.fixtureSha256 != fixtureSha) {
    std::cerr << "TONE3000 lane capture: the fixture SHA-256 is " << fixtureSha << ", not the one required\n";
    return;
  }
  const auto audio = pulp::audio::read_audio_file(launch.fixture.string());
  if (!audio || audio->num_channels() != 2) {
    std::cerr << "TONE3000 lane capture: the fixture must be a readable stereo WAV\n";
    return;
  }
  while (!quad || !quad->ready())
    if (!pause(milliseconds(100))) return;
  if (audio->sample_rate != static_cast<std::uint32_t>(quad->sampleRate())) {
    std::cerr << "TONE3000 lane capture: the fixture is " << audio->sample_rate
              << " Hz but the device runs at " << quad->sampleRate() << " Hz. Convert it first.\n";
    return;
  }
  if (!quad->setCaptureFixture(audio->channels[0], audio->channels[1], fixtureSha) || !quad->prepareCapture()) {
    std::cerr << "TONE3000 lane capture: the fixture or the device block size cannot be captured\n";
    return;
  }
  if (!pause(duration<double>(launch.warmupSeconds))) return;
  const auto earliest = static_cast<std::uint64_t>(
      duration_cast<nanoseconds>(steady_clock::now().time_since_epoch() + milliseconds(250)).count());
  if (!quad->armCapture(earliest)) {
    std::cerr << "TONE3000 lane capture: all four lanes must be on the A2 GPU with one model block to arm\n";
    return;
  }
  std::cerr << "TONE3000 lane capture: recording all four lanes\n";
  while (!quad->captureFinished())
    if (!pause(milliseconds(50))) return;
  const auto result = quad->takeCapture();
  const auto path = result ? t3k::QuadProcessor::writeEvidence(*result, launch.evidenceDirectory) : std::nullopt;
  if (!path) std::cerr << "TONE3000 lane capture: could not write the evidence\n";
  else std::cerr << "TONE3000 lane capture: " << (result->complete ? "complete" : "INCOMPLETE")
                 << ", evidence at " << path->string() << '\n';
}

}  // namespace

int main(int argc, char** argv) {
  std::vector<std::string_view> arguments(argv + 1, argv + argc);
  launch = t3k::parseLaunch(arguments);
  if (!launch.error.empty()) {
    std::cerr << launch.error << '\n'
              << "Usage: " << argv[0]
              << " [--upstream | --a2-lanes-support | [--model <file.nam>] [--cabinet <file.wav>]"
                 " [--a2-lanes 4 [--a2-heard-lane <0-3>] [--lane-model <0-3>=<file.nam>]"
                 " [--lane-cabinet <0-3>=<file.wav>] [--a2-gpu on|off] [--a2-tier lite|full]"
                 " [--a2-lane-fixture <48k stereo.wav> --a2-lane-evidence <directory> [--a2-lane-fixture-sha256 <hex>] [--a2-lane-warmup <s>]]]]\n";
    return 2;
  }
  if (launch.upstream) {
    std::cout << "TONE3000 " << t3k::upstream::version << '\n'
              << t3k::upstream::repository << "/commit/" << t3k::upstream::commit << '\n';
    if (!t3k::upstream::releaseNotesUrl.empty())
      std::cout << t3k::upstream::releaseNotesUrl << '\n';
    return 0;
  }
  if (launch.lanesSupport) {
    std::cout << t3k::quadLanesMarker << '\n';
    return 0;
  }

  try {
    pulp::format::StandaloneApp app(createStandalone);
    pulp::format::StandaloneConfig config;
    config.sample_rate = 48000;
    config.input_channels = 2;
    config.output_channels = 2;
    app.set_config(config);
    struct Joiner {
      std::thread thread;
      ~Joiner() {
        quitting = true;
        if (thread.joinable()) thread.join();
      }
    } capture;
    if (launch.quad() && !launch.fixture.empty()) capture.thread = std::thread(qualificationCapture);
    return app.run_with_editor() ? 0 : 1;
  } catch (const std::exception& error) {
    std::cerr << "Unable to open TONE3000: " << error.what() << '\n';
    return 1;
  }
}
