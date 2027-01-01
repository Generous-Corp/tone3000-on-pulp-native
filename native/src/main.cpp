#include "Processor.hpp"
#include "QuadLaunch.hpp"
#include "QuadProcessor.hpp"
#include "UpstreamSource.hpp"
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

void startupLane(t3k::Processor& processor, const std::filesystem::path& model,
                 const std::filesystem::path& cabinet) {
  if (!model.empty()) processor.loadModel(model);
  if (!cabinet.empty()) processor.loadCabinet(cabinet);
}

std::unique_ptr<pulp::format::Processor> createStandalone() {
  if (!launch.quad()) {
    auto processor = createTone3000Standalone();
    startupLane(static_cast<t3k::Processor&>(*processor), launch.model, launch.cabinet);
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
  if (!launch.fixture.empty()) {
    // The processor owns the worker: it starts after prepare and is joined before release or destruction.
    t3k::QuadProcessor::Qualification qualification;
    qualification.fixture = launch.fixture;
    qualification.evidence = launch.evidenceDirectory;
    qualification.requiredSha256 = launch.fixtureSha256;
    qualification.warmupSeconds = launch.warmupSeconds;
    processor->configureQualification(std::move(qualification));
  }
  return processor;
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
    config.persist_plugin_state = launch.persistsPluginState();
    app.set_config(config);
    return app.run_with_editor() ? 0 : 1;
  } catch (const std::exception& error) {
    std::cerr << "Unable to open TONE3000: " << error.what() << '\n';
    return 1;
  }
}
