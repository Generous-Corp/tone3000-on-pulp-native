#include "Processor.hpp"
#include "UpstreamSource.hpp"
#include <pulp/format/standalone.hpp>

#include <iostream>
#include <string_view>

namespace {

std::filesystem::path startupModel, startupCabinet;

std::unique_ptr<pulp::format::Processor> createStandalone() {
  auto processor = std::make_unique<t3k::Processor>();
  if (!startupModel.empty()) processor->loadModel(startupModel);
  if (!startupCabinet.empty()) processor->loadCabinet(startupCabinet);
  return processor;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 2 && std::string_view(argv[1]) == "--upstream") {
    std::cout << "TONE3000 " << t3k::upstream::version << '\n'
              << t3k::upstream::repository << "/commit/" << t3k::upstream::commit << '\n';
    if (!t3k::upstream::releaseNotesUrl.empty())
      std::cout << t3k::upstream::releaseNotesUrl << '\n';
    return 0;
  }
  for (int i = 1; i < argc; i += 2) {
    const std::string_view option(argv[i]);
    if (i + 1 < argc && option == "--model" && startupModel.empty()) {
      startupModel = argv[i + 1];
    } else if (i + 1 < argc && option == "--cabinet" && startupCabinet.empty()) {
      startupCabinet = argv[i + 1];
    } else {
      std::cerr << "Usage: " << argv[0] << " [--upstream | [--model <file.nam>] [--cabinet <file.wav>]]\n";
      return 2;
    }
  }

  try {
    pulp::format::StandaloneApp app(createStandalone);
    pulp::format::StandaloneConfig config;
    config.sample_rate = 48000;
    config.input_channels = 2;
    config.output_channels = 2;
    app.set_config(config);
    return app.run_with_editor() ? 0 : 1;
  } catch (const std::exception& error) {
    std::cerr << "Unable to open TONE3000: " << error.what() << '\n';
    return 1;
  }
}
