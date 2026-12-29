#include "src/Processor.hpp"
#include "A2AdmissionReport.hpp"
#include "RenderPacing.hpp"
#include "RenderThreadReport.hpp"

#include <cmath>
#include <pulp/audio/audio_file.hpp>
#include <pulp/format/headless.hpp>
#include <pulp/host/plugin_slot.hpp>
#include <pulp/runtime/trace_session.hpp>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <mutex>
#include <iterator>
#include <locale>
#include <sstream>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <mach/mach.h>
#include <sys/qos.h>
#include <sys/resource.h>
#endif

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <io.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace t3k {

// Canonical frame-major payload used by admission receipts. Keep this outside
// the timed render loop and encode each Float32 bit pattern explicitly as
// little-endian bytes, including signed zero.
std::string canonicalInterleavedSha256(const pulp::audio::AudioFileData& audio) {
  static_assert(std::numeric_limits<float>::is_iec559);
  if (audio.channels.empty()) return {};
  const auto frames = audio.channels.front().size();
  for (const auto& channel : audio.channels)
    if (channel.size() != frames) return {};
  std::vector<std::uint8_t> payload;
  payload.reserve(frames * audio.channels.size() * sizeof(float));
  for (std::size_t frame = 0; frame < frames; ++frame)
    for (const auto& channel : audio.channels) {
      std::uint32_t bits = 0;
      static_assert(sizeof(bits) == sizeof(channel[frame]));
      std::memcpy(&bits, &channel[frame], sizeof(bits));
      payload.push_back(static_cast<std::uint8_t>(bits));
      payload.push_back(static_cast<std::uint8_t>(bits >> 8));
      payload.push_back(static_cast<std::uint8_t>(bits >> 16));
      payload.push_back(static_cast<std::uint8_t>(bits >> 24));
    }
  return pulp::runtime::sha256_hex(payload.data(), payload.size());
}

// Headless renderer only. Read the node after the last callback and before
// release clears the shadow counters. These are snapshots, not a worker drain.
// In particular a double miss may be counted as fallback by the transport.
struct RenderShadowReport {
  static void writeA2Header(unsigned rate, std::size_t block, unsigned instances,
                            std::string_view role) {
    std::cout << "a2_renderer_header role=" << role
              << " host_rate=" << rate
              << " host_block_frames=" << block
              << " instance_count=" << instances << '\n';
  }

  // Preserve the successful receipt format. A tripped run must fail even
  // the older strict delivery readers that do not know about protection.
  static void writeProtection(const Processor::GpuStatus& status) {
    if (status.dropoutBlocks || status.protectedCpuBlocks)
      std::cout << " dropout_blocks=" << status.dropoutBlocks
                << " protected_cpu_blocks=" << status.protectedCpuBlocks;
  }

  // Use the same post-render snapshot as the delivery counters. The hosts
  // are released before file output, so reporting must never revisit them.
  static void writeA2Worker(std::size_t index, const Processor::GpuStatus& status) {
    if (status.a2RealtimeWorkers + status.a2FallbackWorkers)
      std::cerr << "a2_worker index=" << index << " lead_blocks=" << t3k::a2::providerConfig.lead
                << " realtime=" << status.a2RealtimeWorkers
                << " sdk_fallback=" << status.a2FallbackWorkers << '\n';
  }

  static void writeA2(const Processor::GpuStatus& status) {
    if (status.a2LiteStages + status.a2FullStages == 0) return;
    std::cout << " a2_lite_stages=" << status.a2LiteStages
              << " a2_full_stages=" << status.a2FullStages
              << " active_a2_gpu_stages=" << status.activeA2GpuStages
              << " a2_refusal=" << (status.a2Refusal.empty() ? "none" : status.a2Refusal);
  }

  // Hash once after processing. Only a paced GPU capture can report admission.
  // CPU references and isolated controls report selection separately.
  static void writeA2Evidence(const Processor& processor, std::size_t index,
                              const Processor::GpuStatus& status, bool measuredRealtime,
                              bool completeCapture, unsigned hostRate,
                              std::size_t referenceDelay,
                              const pulp::audio::AudioFileData& laneInput,
                              const pulp::audio::AudioFileData& laneOutput,
                              bool isolatedControl) {
#if T3K_HAS_A2_PROVIDER_API
    if (!completeCapture) return;
    if (status.requested) {
      if (!canReportA2Admission(status, measuredRealtime)) return;
    } else if (!canReportA2Control(status) ||
               !validA2ReferenceChainDelay(hostRate, referenceDelay)) return;
    std::lock_guard lock(processor.rigMutex_);
    const auto& rig = *processor.rig_;
    if (rig.route || rig.gpuRequested != status.requested || rig.blocks.size() != 1) return;
    const auto& block = rig.blocks.front();
    const auto model = std::get_if<Processor::ModelAsset>(&block.asset);
    if (!block.settings.enabled || !model || !*model || !(*model)->bytes) return;
    if (!hasFullWetA2Mix(block.settings.mix)) return;
    const auto& stage = (*model)->stage;
    if (!stage.active() || stage.gpuEligibility() != GpuEligibility::A2 ||
        static_cast<bool>(stage.gpu_) != status.requested) return;
    const auto a2Status = stage.a2Status();
    if (!a2Status.tier || a2Status.providerActive != status.requested ||
        !a2Status.eligible || !a2Status.reason.empty()) return;
    const bool lite = a2Status.tier->kind == A2Model::Kind::Lite;
    if (status.a2LiteStages != static_cast<std::size_t>(lite)) return;
    const auto inputSha = canonicalInterleavedSha256(laneInput);
    const auto outputSha = canonicalInterleavedSha256(laneOutput);
    if (inputSha.empty() || outputSha.empty()) return;
    // The artifact digest alone is shared by all children of a container.
    const auto& bytes = *(*model)->bytes;
    if (bytes.empty()) return;
    if (status.requested) {
      const auto id = stage.a2_.admissionId();
      const auto approved = a2::approvedDigest(id);
      if (id.empty() || approved.empty()) return;
      std::cout << "a2_admission index=" << index
                << " input_sha256=" << inputSha
                << " output_sha256=" << outputSha
                << " record_filename=" << id << " record_sha256=" << approved;
    } else {
      std::cout << "a2_control index=" << index
                << " role=" << (isolatedControl ? "isolated" : "reference")
                << " input_sha256=" << inputSha
                << " output_sha256=" << outputSha;
    }
    std::cout << " serialized_model_sha256=" << pulp::runtime::sha256_hex(bytes.data(), bytes.size())
              << " tier=" << (lite ? "Lite" : "Full")
              << " selected_child_index=" << a2Status.tier->index;
    if (status.requested) std::cout << " provider_admitted=1";
    std::cout << '\n';
#else
    (void)processor; (void)index; (void)status; (void)measuredRealtime;
    (void)completeCapture; (void)hostRate; (void)referenceDelay;
    (void)laneInput; (void)laneOutput; (void)isolatedControl;
#endif
  }

  static void writeEarlyCallbacks(const Processor::GpuStatus& status, std::size_t instance) {
    for (std::size_t i = 0; i < status.a2EarlyCallbacks.size(); ++i) {
      const auto gap = status.a2EarlyCallbacks[i];
      if (gap.required_ns)
        std::cout << "a2_early_callback index=" << instance << " stage=" << i
                  << " observed_ns=" << gap.observed_ns << " required_ns=" << gap.required_ns << '\n';
    }
  }

  // The transport worker and the shadow CPU worker are separate threads.
  // This flag reports the startup request on the transport worker only.
  template <typename Stats>
  static const char* transportQos(const Stats& stats) noexcept {
    if constexpr (requires { stats.worker_interactive_qos; })
      return stats.worker_interactive_qos ? "1" : "0";
    return "unavailable";
  }

  static const char* renderQos() noexcept {
#if defined(__APPLE__)
    switch (qos_class_self()) {
      case QOS_CLASS_USER_INTERACTIVE: return "user_interactive";
      case QOS_CLASS_USER_INITIATED: return "user_initiated";
      case QOS_CLASS_DEFAULT: return "default";
      case QOS_CLASS_UTILITY: return "utility";
      case QOS_CLASS_BACKGROUND: return "background";
      case QOS_CLASS_UNSPECIFIED: return "unspecified";
      default: return "unknown";
    }
#else
    return "unavailable";
#endif
  }

  static void write(const Processor& processor, std::size_t instance, const char* renderThreadQos) {
    using Mode = pulp::gpu_audio::GpuAudioShadowMode;
    std::ostringstream report;
    report.imbue(std::locale::classic());
    report << std::setprecision(std::numeric_limits<float>::max_digits10);
    {
      std::lock_guard lock(processor.rigMutex_);
      for (std::size_t i = 0; i < processor.rig_->blocks.size(); ++i) {
        const auto& block = processor.rig_->blocks[i];
        const auto* model = std::get_if<Processor::ModelAsset>(&block.asset);
        if (!block.settings.enabled || !model || !(*model)->stage.gpu_) continue;
        const auto& node = *(*model)->stage.gpu_;
        const auto status = node.status_snapshot();
        const auto shadow = node.shadow_status();
        const auto transport = node.transport_.stats();
        const auto mode = status.shadow_mode == Mode::Worker ? "worker" :
                          status.shadow_mode == Mode::Inline ? "inline" : "none";
        report << "shadow index=" << instance << " stage=" << i << " mode=" << mode
               << " inline_cost_total_pct=" << shadow.inline_cost_total_pct
               << " delivered=" << node.delivery().cpu_fallback_blocks
               << " late=" << status.shadow_late_blocks
               << " double_miss=" << status.shadow_double_miss_blocks
               << " input_dropped=" << shadow.shadow_input_dropped
               << " resyncs=" << shadow.shadow_resyncs
               << " worker_interactive_qos=" << transportQos(transport)
               << " render_thread_qos=" << renderThreadQos << '\n';
      }
    }
    std::cout << report.str();
  }
};

}  // namespace t3k

namespace {

using Clock = std::chrono::steady_clock;

// Missing outputs have no inode yet. Compare the real parent directories
// and reject ambiguous spellings before starting tracing or saving the rig.
bool sameOutput(const std::filesystem::path& a, const std::filesystem::path& b) {
  namespace fs = std::filesystem;
  if (fs::exists(a) || fs::exists(b))
    return fs::exists(a) && fs::exists(b) && fs::equivalent(a, b);
  if (!fs::equivalent(fs::absolute(a).parent_path(), fs::absolute(b).parent_path()))
    return false;
#if defined(__APPLE__)
  auto left = CFStringCreateWithFileSystemRepresentation(nullptr, a.filename().c_str());
  auto right = CFStringCreateWithFileSystemRepresentation(nullptr, b.filename().c_str());
  const bool match = !left || !right ||
      CFStringCompare(left, right, kCFCompareCaseInsensitive | kCFCompareNonliteral) == kCFCompareEqualTo;
  if (left) CFRelease(left);
  if (right) CFRelease(right);
  return match;
#elif defined(_WIN32)
  return _wcsicmp(a.filename().c_str(), b.filename().c_str()) == 0;
#else
  return a.filename() == b.filename();
#endif
}

// Until the option list is complete a regular-file diagnostic could
// overwrite an input, a generated lane, or a member of a plug-in bundle.
bool diagnosticStreamIsSafe(int descriptor) noexcept {
#if defined(_WIN32)
  if (descriptor < 0) return false;
  const auto handle = _get_osfhandle(descriptor);
  if (handle == -1 || handle == -2) return false;
  const auto type = GetFileType(reinterpret_cast<HANDLE>(handle));
  return type == FILE_TYPE_CHAR || type == FILE_TYPE_PIPE;
#else
  struct stat status {};
  return ::fstat(descriptor, &status) == 0 && !S_ISREG(status.st_mode);
#endif
}

// A redirect opens the file before launch. Compare file identity so a
// differently named hard link cannot invalidate the renderer's receipts.
bool sameOpenOutput(const std::filesystem::path& destination, int descriptor) {
#if defined(_WIN32)
  if (descriptor < 0) return false;
  const auto native = _get_osfhandle(descriptor);
  if (native == -1 || native == -2) return false;
  const auto descriptorHandle = reinterpret_cast<HANDLE>(native);
  BY_HANDLE_FILE_INFORMATION descriptorInfo{};
  if (!GetFileInformationByHandle(descriptorHandle, &descriptorInfo) ||
      (descriptorInfo.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
    return false;
  const auto pathHandle = CreateFileW(destination.c_str(), 0,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (pathHandle == INVALID_HANDLE_VALUE) return false;
  BY_HANDLE_FILE_INFORMATION pathInfo{};
  const bool readable = GetFileInformationByHandle(pathHandle, &pathInfo) != 0;
  CloseHandle(pathHandle);
  return readable && !(pathInfo.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
         pathInfo.dwVolumeSerialNumber == descriptorInfo.dwVolumeSerialNumber &&
         pathInfo.nFileIndexHigh == descriptorInfo.nFileIndexHigh &&
         pathInfo.nFileIndexLow == descriptorInfo.nFileIndexLow;
#else
  struct stat pathStatus {}, descriptorStatus {};
  return ::fstat(descriptor, &descriptorStatus) == 0 && S_ISREG(descriptorStatus.st_mode) &&
         ::stat(destination.c_str(), &pathStatus) == 0 &&
         pathStatus.st_dev == descriptorStatus.st_dev && pathStatus.st_ino == descriptorStatus.st_ino;
#endif
}

bool pathInside(const std::filesystem::path& candidate, const std::filesystem::path& root) {
  namespace fs = std::filesystem;
  // Check directory identity, including aliases on case-insensitive
  // volumes. Resolve existing symlinks even when the leaf is new.
  auto parent = fs::weakly_canonical(fs::absolute(candidate)).parent_path();
  while (!parent.empty()) {
    if (fs::exists(parent) && fs::equivalent(parent, root)) return true;
    const auto next = parent.parent_path();
    if (next == parent) break;
    parent = next;
  }
  return false;
}

#if defined(__APPLE__)
struct ProcessSample {
  long long cpuUs;
  uint64_t residentBytes;
  uint64_t peakResidentBytes;
};

ProcessSample sampleProcess() {
  rusage usage{};
  mach_task_basic_info_data_t info{};
  mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
  if (getrusage(RUSAGE_SELF, &usage) != 0 ||
      task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info), &count)
          != KERN_SUCCESS)
    throw std::runtime_error("Could not read benchmark process resources");
  const auto microseconds = [](const timeval& time) {
    return 1'000'000LL * time.tv_sec + time.tv_usec;
  };
  return {microseconds(usage.ru_utime) + microseconds(usage.ru_stime), info.resident_size,
          static_cast<uint64_t>(usage.ru_maxrss)};
}
#endif

std::filesystem::path modelPath, cabinetPath;
bool gpuRequested = false;
bool gateOff = false;
unsigned referenceChainDelay = 0;
std::vector<std::pair<bool, std::filesystem::path>> appendedBlocks;
std::vector<std::pair<std::size_t, t3k::BlockSettings>> blockSettings;
enum class A2ControlRole { automatic, isolated, reference };
A2ControlRole a2ControlRole = A2ControlRole::automatic;

std::unique_ptr<pulp::format::Processor> createModelProcessor() {
  auto processor = t3k::Processor::makeDelayReference(referenceChainDelay);
  if (modelPath.extension() == ".tonepreset") return processor;
  processor->setGpuRequested(gpuRequested);
  processor->loadModel(modelPath);
  if (!cabinetPath.empty()) processor->loadCabinet(cabinetPath);
  for (const auto& [model, path] : appendedBlocks) {
    if (model) processor->loadModel(path, true);
    else processor->loadCabinet(path, true);
  }
  for (const auto& [index, settings] : blockSettings)
    if (!processor->setBlockSettings(index, settings))
      throw std::runtime_error("Invalid block index or settings");
  return processor;
}

void loadPresetInput(pulp::format::HeadlessHost& host) {
  if (gateOff) host.state().set_value(t3k::gateEnabledId, 0.0f);
  if (modelPath.extension() != ".tonepreset") return;
  auto& processor = static_cast<t3k::Processor&>(*host.processor());
  const auto values = processor.loadPreset(modelPath);
  for (std::size_t i = 0; i < values.size(); ++i)
    host.state().set_value(t3k::controls[i].id, values[i]);
}

}  // namespace

int main(int argc, char** argv) {
#if defined(_WIN32)
  const int stderrDescriptor = _fileno(stderr);
  const int stdoutDescriptor = _fileno(stdout);
#else
  const int stderrDescriptor = STDERR_FILENO;
  const int stdoutDescriptor = STDOUT_FILENO;
#endif
  bool canDiagnose = diagnosticStreamIsSafe(stderrDescriptor);
  if (argc < 4) {
    if (!canDiagnose && (argc > 1 || std::getenv("PULP_TRACE_PATH"))) return 2;
    std::cerr << "Usage: " << argv[0]
              << " <file.nam|file.tonepreset> <input.wav> <output.wav> [timings.txt]"
                 " [--restore-headless-state <file> (uses saved rig instead of positional model)]"
                 " [--cabinet <file.wav>] [--block <frames>] [--gate off]"
                 " [--append-model <file.nam> | --append-ir <file.wav>]..."
                 " [--block-settings <index,input,output,mix[,size,normalize]>]"
                 " [--vst3 <bundle> [--state <component-state-file> | --default-state on]"
                 " [--settle-ms <ms>] [--preroll <blocks>]]"
                 " [--metrics <file.json>] [--save-state <file>] [--gpu on] [--pace on]"
                 " [--reference-chain-delay <frames>] [--deadline-burst on] [--instances <1..64>]"
                 " [--lane-output-prefix <path>] [--deadline-telemetry <path>] [--shadow-report on]"
                 " [--a2-control-role <isolated|reference>]"
                 " [--thread-report <file.json>]\n";
    return 2;
  }

  try {
    modelPath = argv[1];
    std::filesystem::path vst3Path, statePath, saveStatePath, laneOutputPrefix, deadlineTelemetryPath;
    std::filesystem::path threadReportPath;
    std::size_t block = 128;
    unsigned instanceCount = 1;
    unsigned settleMs = 0;
    unsigned prerollBlocks = 0;
    bool pace = false;
    bool deadlineBurst = false;
    bool shadowReport = false;
    bool defaultState = false;
    std::filesystem::path restoreHeadless;
    const char* timingPath = nullptr;
    const char* metricsPath = nullptr;
    int option = 4;
    if (option < argc && !std::string_view(argv[option]).starts_with("--"))
      timingPath = argv[option++];
    for (; option < argc; option += 2) {
      const std::string_view name(argv[option]);
      if (option + 1 == argc) throw std::runtime_error("Missing value for " + std::string(name));
      if (name == "--gpu") {
        if (std::string_view(argv[option + 1]) != "on")
          throw std::runtime_error("Expected --gpu on");
        gpuRequested = true;
      } else if (name == "--shadow-report") {
        if (shadowReport || std::string_view(argv[option + 1]) != "on")
          throw std::runtime_error("Expected one --shadow-report on");
        shadowReport = true;
      } else if (name == "--pace") {
        if (std::string_view(argv[option + 1]) != "on")
          throw std::runtime_error("Expected --pace on");
        pace = true;
      } else if (name == "--deadline-burst") {
        if (std::string_view(argv[option + 1]) != "on")
          throw std::runtime_error("Expected --deadline-burst on");
        deadlineBurst = true;
      } else if (name == "--gate") {
        if (std::string_view(argv[option + 1]) != "off")
          throw std::runtime_error("Expected --gate off");
        gateOff = true;
      } else if (name == "--cabinet") {
        cabinetPath = argv[option + 1];
      } else if (name == "--append-model" || name == "--append-ir") {
        appendedBlocks.emplace_back(name == "--append-model", argv[option + 1]);
      } else if (name == "--block-settings") {
        std::istringstream fields(argv[option + 1]);
        fields.imbue(std::locale::classic());
        std::size_t index = 0;
        char first = 0, second = 0, third = 0;
        t3k::BlockSettings settings;
        if (!(fields >> index >> first >> settings.input >> second >> settings.output >> third >> settings.mix) ||
            first != ',' || second != ',' || third != ',')
          throw std::runtime_error("Expected --block-settings index,input,output,mix[,size,normalize]");
        if ((fields >> std::ws).peek() != EOF) {
          char fourth = 0, fifth = 0;
          int normalize = 0;
          if (!(fields >> fourth >> settings.modelSize >> fifth >> normalize) ||
              fourth != ',' || fifth != ',' || (normalize != 0 && normalize != 1) ||
              (fields >> std::ws).peek() != EOF)
            throw std::runtime_error("Expected model size and normalize (0 or 1)");
          settings.normalizeModel = normalize == 1;
        }
        blockSettings.emplace_back(index, settings);
      } else if (name == "--vst3") {
        vst3Path = argv[option + 1];
      } else if (name == "--state") {
        statePath = argv[option + 1];
      } else if (name == "--restore-headless-state") {
        if (!restoreHeadless.empty() || !*argv[option + 1])
          throw std::runtime_error("Expected one nonempty headless state path");
        restoreHeadless = argv[option + 1];
      } else if (name == "--default-state") {
        if (std::string_view(argv[option + 1]) != "on")
          throw std::runtime_error("Expected --default-state on");
        defaultState = true;
      } else if (name == "--save-state") {
        saveStatePath = argv[option + 1];
      } else if (name == "--thread-report") {
        threadReportPath = argv[option + 1];
      } else if (name == "--metrics") {
        metricsPath = argv[option + 1];
      } else if (name == "--lane-output-prefix") {
        laneOutputPrefix = argv[option + 1];
      } else if (name == "--deadline-telemetry") {
        deadlineTelemetryPath = argv[option + 1];
      } else if (name == "--a2-control-role") {
        if (a2ControlRole != A2ControlRole::automatic)
          throw std::runtime_error("Duplicate --a2-control-role");
        const std::string_view role(argv[option + 1]);
        if (role == "isolated") a2ControlRole = A2ControlRole::isolated;
        else if (role == "reference") a2ControlRole = A2ControlRole::reference;
        else throw std::runtime_error("Unsupported --a2-control-role, expected isolated or reference");
      } else if (name == "--instances") {
        const std::string_view number(argv[option + 1]);
        const auto [end, error] = std::from_chars(number.data(), number.data() + number.size(), instanceCount);
        if (error != std::errc{} || end != number.data() + number.size() || instanceCount < 1 || instanceCount > 64)
          throw std::runtime_error("Instances must be between 1 and 64");
      } else if (name == "--reference-chain-delay") {
        const std::string_view number(argv[option + 1]);
        const auto [end, error] = std::from_chars(number.data(), number.data() + number.size(), referenceChainDelay);
        if (error != std::errc{} || end != number.data() + number.size() ||
            referenceChainDelay == 0 || referenceChainDelay > 6144)
          throw std::runtime_error("Reference chain delay must be between 1 and 6144 frames");
      } else if (name == "--settle-ms" || name == "--preroll") {
        auto& value = name == "--settle-ms" ? settleMs : prerollBlocks;
        const std::string_view number(argv[option + 1]);
        const auto [end, error] = std::from_chars(number.data(), number.data() + number.size(), value);
        if (error != std::errc{} || end != number.data() + number.size() || value > 60000)
          throw std::runtime_error(std::string(name) + " must be between 0 and 60000");
      } else if (name == "--block") {
        const std::string_view number(argv[option + 1]);
        const auto [end, error] = std::from_chars(number.data(), number.data() + number.size(), block);
        if (error != std::errc{} || end != number.data() + number.size() || block == 0 || block > 8192)
          throw std::runtime_error("Block size must be between 1 and 8192");
      } else {
        throw std::runtime_error("Unknown option: " + std::string(name));
      }
    }
    // Reject every destination alias before reading an input, loading a
    // processor, or starting tracing. This includes generated lane WAVs,
    // timing sidecars, and files opened by shell redirection.
    const char* trace = std::getenv("PULP_TRACE_PATH");
    std::vector<std::filesystem::path> destinations{argv[3]};
    if (timingPath) destinations.emplace_back(timingPath);
    if (!deadlineTelemetryPath.empty()) destinations.push_back(deadlineTelemetryPath);
    if (!saveStatePath.empty()) destinations.push_back(saveStatePath);
    if (metricsPath) destinations.emplace_back(metricsPath);
    if (trace && *trace) destinations.emplace_back(trace);
    if (!laneOutputPrefix.empty())
      for (unsigned index = 1; index < instanceCount; ++index)
        destinations.push_back(laneOutputPrefix.string() + "-" + std::to_string(index + 1) + ".wav");
    if (!threadReportPath.empty()) destinations.push_back(threadReportPath);
    std::vector<std::filesystem::path> inputs{
        argv[1], argv[2], statePath, cabinetPath, restoreHeadless, vst3Path};
    for (const auto& [model, path] : appendedBlocks) inputs.push_back(path);
    // A directory bundle is consumed as a unit. Protect each existing
    // file by identity too, since a hard link can live outside the bundle.
    const bool bundle = !vst3Path.empty() && std::filesystem::is_directory(vst3Path);
    if (bundle) {
      for (const auto& member : std::filesystem::recursive_directory_iterator(vst3Path)) {
        if (member.is_symlink() && member.is_directory() && !pathInside(member.path(), vst3Path))
          throw std::runtime_error("VST3 bundle directory points outside the bundle");
        if (member.is_regular_file()) inputs.push_back(member.path());
      }
    }
    std::vector<std::filesystem::path> protectedPaths = destinations;
    protectedPaths.insert(protectedPaths.end(), inputs.begin(), inputs.end());
    // Reporting a refusal to a redirected stderr would itself change the
    // destination. Refuse silently if that diagnostic channel is unsafe.
    for (const auto& path : protectedPaths)
      if (!path.empty() && sameOpenOutput(path, stderrDescriptor)) return 2;
    canDiagnose = true;
    for (const auto& path : protectedPaths)
      if (!path.empty() && sameOpenOutput(path, stdoutDescriptor))
        throw std::runtime_error("Conflicting output destinations");
    for (const auto& destination : destinations)
      if (std::filesystem::is_symlink(destination) && !std::filesystem::exists(destination))
        throw std::runtime_error("Conflicting output: dangling symlink");
    for (std::size_t left = 0; left < destinations.size(); ++left)
      for (std::size_t right = left + 1; right < destinations.size(); ++right)
        if (sameOutput(destinations[left], destinations[right]))
          throw std::runtime_error(destinations[right] == threadReportPath
              ? "Conflicting output: the thread report names another file"
              : "Conflicting output destinations");
    if (bundle)
      for (const auto& destination : destinations)
        if (pathInside(destination, vst3Path))
          throw std::runtime_error("Conflicting output: destination is inside the VST3 bundle");
    for (const auto& destination : destinations)
      for (const auto& inputPath : inputs)
        if (!inputPath.empty() && sameOutput(destination, inputPath))
          throw std::runtime_error(destination == threadReportPath
              ? "Conflicting output: the thread report names another file"
              : "Cannot overwrite a render input");

    auto input = pulp::audio::read_audio_file(argv[2]);
    if (!input || input->empty() || input->num_channels() != 2 ||
        (input->sample_rate != t3k::ChainRate::baseRate && !t3k::ChainRate::needsConversion(input->sample_rate)))
      throw std::runtime_error("Expected nonempty stereo PCM at a supported host rate");

    if (shadowReport && !vst3Path.empty())
      throw std::runtime_error("--shadow-report requires a headless render");
    if (referenceChainDelay &&
        (gpuRequested || !vst3Path.empty() || modelPath.extension() == ".tonepreset"))
      throw std::runtime_error("Reference chain delay requires a headless CPU model render");
    if (!restoreHeadless.empty()) {
      pace = true;  // The saved preference may enable asynchronous GPU execution.
      if (!vst3Path.empty() || !statePath.empty() || defaultState || gpuRequested ||
          modelPath.extension() == ".tonepreset" || !cabinetPath.empty() ||
          !appendedBlocks.empty() || !blockSettings.empty() || instanceCount != 1 || deadlineBurst)
        throw std::runtime_error("Headless restore requires one instance and no rig overrides");
      if (!std::filesystem::is_regular_file(restoreHeadless))
        throw std::runtime_error("Expected a regular headless state file");
    }
    if (gateOff && (modelPath.extension() == ".tonepreset" || !statePath.empty() || defaultState ||
                    !restoreHeadless.empty()))
      throw std::runtime_error("--gate off applies only to a rig built from a model");
    if (gpuRequested && !statePath.empty())
      throw std::runtime_error("--state already supplies the saved GPU preference");
    if (defaultState && (vst3Path.empty() || !statePath.empty() || gpuRequested ||
                         !cabinetPath.empty() || !appendedBlocks.empty() || !blockSettings.empty()))
      throw std::runtime_error("--default-state requires --vst3 and no state or rig overrides");
    if (modelPath.extension() == ".tonepreset" &&
        (gpuRequested || !statePath.empty() || !cabinetPath.empty() ||
         !appendedBlocks.empty() || !blockSettings.empty()))
      throw std::runtime_error("A preset already supplies the rig, controls and GPU preference");
    if (a2ControlRole != A2ControlRole::automatic && gpuRequested)
      throw std::runtime_error("Explicit A2 control role conflicts with requested GPU delivery");
    if (a2ControlRole != A2ControlRole::automatic && !vst3Path.empty())
      throw std::runtime_error("Explicit A2 control roles require a headless model or preset");
    if ((!statePath.empty() || settleMs != 0 || prerollBlocks != 0) && vst3Path.empty())
      throw std::runtime_error("--state, --settle-ms, and --preroll require --vst3");
    if (instanceCount > 1 && (!saveStatePath.empty() || deadlineBurst || !timingPath))
      throw std::runtime_error("Multiple instances require a timing output and do not support state export or deadline bursts");
    if (!laneOutputPrefix.empty() && instanceCount == 1)
      throw std::runtime_error("--lane-output-prefix requires multiple instances");
    if (a2ControlRole == A2ControlRole::isolated && instanceCount != 1)
      throw std::runtime_error("--a2-control-role isolated requires one instance");
    constexpr std::size_t burstStart = 128;
    constexpr std::size_t burstEnd = burstStart + 32;
    if (deadlineBurst && ((!gpuRequested && statePath.empty()) ||
                          input->num_frames() <= burstEnd * block))
      throw std::runtime_error("--deadline-burst requires --gpu on or a saved GPU state and more than 160 blocks");
#if !defined(__APPLE__)
    if (metricsPath) throw std::runtime_error("--metrics requires macOS");
    if (!threadReportPath.empty()) throw std::runtime_error("--thread-report requires macOS");
#endif
    auto saveState = [&](const std::vector<uint8_t>& state) {
      if (saveStatePath.empty()) return;
      if (state.empty()) throw std::runtime_error("No state to save");
      std::ofstream file(saveStatePath, std::ios::binary);
      if (!file.write(reinterpret_cast<const char*>(state.data()), state.size()))
        throw std::runtime_error("Could not write component state");
    };
    const bool paced = pace || gpuRequested || deadlineBurst;
    if (!deadlineTelemetryPath.empty() && !paced)
      throw std::runtime_error("--deadline-telemetry requires paced rendering");
    const bool tracing = paced && std::getenv("PULP_TRACE_PATH") &&
                         pulp::runtime::Tracing::start();
    [[maybe_unused]] Clock::duration pluginLoad{}, stateRestoreCall{}, pluginPrepare{};
    [[maybe_unused]] Clock::duration pluginLoadTotal{}, stateRestoreTotal{}, pluginPrepareTotal{};
    std::unique_ptr<pulp::format::HeadlessHost> host;
    std::vector<std::unique_ptr<pulp::format::HeadlessHost>> extraHosts;
    std::unique_ptr<pulp::host::PluginSlot> plugin;
    std::vector<std::unique_ptr<pulp::host::PluginSlot>> extraPlugins;
    bool firstPluginMetrics = true;
    if (!vst3Path.empty()) {
      std::vector<uint8_t> state;
      if (!statePath.empty()) {
        std::ifstream file(statePath, std::ios::binary);
        if (!file) throw std::runtime_error("Could not open VST3 component state");
        state.assign(std::istreambuf_iterator<char>(file), {});
      } else if (!defaultState) {
        pulp::format::HeadlessHost seed(createModelProcessor);
        loadPresetInput(seed);
        state = seed.save_state();
      }
      pulp::host::PluginInfo info;
      info.path = std::filesystem::absolute(vst3Path).string();
      info.name = vst3Path.stem().string();
      info.format = pulp::host::PluginFormat::VST3;
      const auto loadPlugin = [&] {
        auto stageStart = Clock::now();
        auto loaded = pulp::host::PluginSlot::load(info);
        const auto loadElapsed = Clock::now() - stageStart;
        if (firstPluginMetrics) pluginLoad = loadElapsed;
        pluginLoadTotal += loadElapsed;
        if (!loaded) throw std::runtime_error("Could not load VST3 bundle");
        stageStart = Clock::now();
        if (!defaultState && !loaded->restore_state(state))
          throw std::runtime_error("VST3 rejected the component state");
        const auto restoreElapsed = Clock::now() - stageStart;
        if (firstPluginMetrics) stateRestoreCall = restoreElapsed;
        stateRestoreTotal += restoreElapsed;
        pulp::host::PluginHostSettings settings;
        settings.process_mode = paced ? pulp::format::ProcessMode::Realtime
                                      : pulp::format::ProcessMode::Offline;
        if (!loaded->set_host_settings(settings))
          throw std::runtime_error("VST3 host did not accept the requested process mode");
        stageStart = Clock::now();
        if (!loaded->prepare(input->sample_rate, static_cast<int>(block)))
          throw std::runtime_error("Could not prepare VST3 bundle");
        const auto prepareElapsed = Clock::now() - stageStart;
        if (firstPluginMetrics) pluginPrepare = prepareElapsed;
        pluginPrepareTotal += prepareElapsed;
        firstPluginMetrics = false;
        return loaded;
      };
      plugin = loadPlugin();
      for (unsigned index = 1; index < instanceCount; ++index)
        extraPlugins.push_back(loadPlugin());
      std::this_thread::sleep_for(std::chrono::milliseconds(settleMs));
      if (paced) std::cout << "host_latency_samples=" << plugin->latency_samples() << '\n';
      if (!saveStatePath.empty()) saveState(plugin->save_state());
    } else {
      std::vector<uint8_t> restored;
      if (restoreHeadless.empty()) {
        host = std::make_unique<pulp::format::HeadlessHost>(createModelProcessor);
        loadPresetInput(*host);
      } else {
        // A fresh processor must reconstruct the rig exclusively from the
        // saved bytes. Loading the positional model here would mask a bad restore.
        std::ifstream file(restoreHeadless, std::ios::binary | std::ios::ate);
        if (!file) throw std::runtime_error("Could not open headless state");
        // Bound the read before allocation. The rig permits 128 MiB of model
        // and cabinet data plus a small amount of catalog and host metadata.
        constexpr std::streamoff maxStateBytes = 129 * 1024 * 1024;
        const std::streamoff length = file.tellg();
        if (length <= 0 || length > maxStateBytes)
          throw std::runtime_error("Invalid headless state length");
        restored.resize(static_cast<std::size_t>(length));
        file.seekg(0);
        if (!file.read(reinterpret_cast<char*>(restored.data()), length) ||
            file.peek() != std::char_traits<char>::eof() || file.bad())
          throw std::runtime_error("Could not read complete headless state");
        host = std::make_unique<pulp::format::HeadlessHost>(
            +[]() -> std::unique_ptr<pulp::format::Processor> {
              return t3k::Processor::makeDelayReference(referenceChainDelay);
            });
        if (!host->load_state(restored))
          throw std::runtime_error("Headless processor rejected saved state");
        const auto& processor = static_cast<const t3k::Processor&>(*host->processor());
        if (processor.blockCount() == 0)
          throw std::runtime_error("Headless state has no rig");
        if (referenceChainDelay && processor.gpuStatus().requested)
          throw std::runtime_error("Reference chain delay requires saved CPU state");
        // Loading can upgrade an older rig. Compare prepare against the same
        // serializer's canonical output, including the restored GPU preference.
        restored = host->save_state();
        if (restored.empty()) throw std::runtime_error("Could not serialize restored state");
      }
      if (a2ControlRole != A2ControlRole::automatic &&
          static_cast<const t3k::Processor&>(*host->processor()).gpuStatus().requested)
        throw std::runtime_error("Explicit A2 control role conflicts with restored GPU delivery");
      host->prepare(input->sample_rate, static_cast<int>(block), 2, 2);
      if (!restored.empty() || !saveStatePath.empty()) {
        const auto state = host->save_state();
        if (!restored.empty() && state != restored)
          throw std::runtime_error("Headless state changed after prepare");
        saveState(state);
      }
      for (unsigned index = 1; index < instanceCount; ++index) {
        auto extra = std::make_unique<pulp::format::HeadlessHost>(createModelProcessor);
        loadPresetInput(*extra);
        extra->prepare(input->sample_rate, static_cast<int>(block), 2, 2);
        extraHosts.push_back(std::move(extra));
      }
    }
    const auto pluginCount = extraPlugins.size() + (plugin ? 1U : 0U);
    const auto headlessCount = extraHosts.size() + (host ? 1U : 0U);
    if (pluginCount + headlessCount != instanceCount || (pluginCount && headlessCount))
      throw std::runtime_error("Unexpected mix or count of prepared renderer instances");
    pulp::audio::Buffer<float> instanceScratch(2, block);
    // Each extra VST3 slot keeps its own block, compared with slot 0 after the timed call.
    std::vector<pulp::audio::Buffer<float>> slotOutputs;
    std::vector<float> slotDifference;
    if (laneOutputPrefix.empty()) {
      slotOutputs.reserve(extraPlugins.size());
      for (std::size_t index = 0; index < extraPlugins.size(); ++index) slotOutputs.emplace_back(2, block);
      slotDifference.assign(extraPlugins.size(), 0.0f);
    }
    pulp::audio::AudioFileData output{{
        std::vector<float>(input->num_frames()), std::vector<float>(input->num_frames())}, input->sample_rate};
    const auto callbackCount = (input->num_frames() + block - 1) / block;
    std::vector<pulp::audio::AudioFileData> laneInputs, laneOutputs;
    bool a2Inputs = false;
    if (host && !laneOutputPrefix.empty()) {
      const auto status = static_cast<const t3k::Processor&>(*host->processor()).gpuStatus();
      a2Inputs = status.a2LiteStages + status.a2FullStages != 0;
    }
    // Establish capture eligibility before preparing lane inputs. A partial
    // tail remains an ordinary render and cannot trigger Walsh excitation or
    // the four-phase rank gate.
    const bool completeA2Capture =
        t3k::supportsA2LaneAdmission(static_cast<bool>(host), instanceCount, a2Inputs) &&
        t3k::hasAlignedA2Callbacks(input->num_frames(), block, callbackCount);
    if (!laneOutputPrefix.empty()) {
      if (!t3k::validLaneExcitation(completeA2Capture, instanceCount,
                                    input->channels[0], input->channels[1]))
        throw std::runtime_error("Insufficient four-lane A2 input rank: weak or missing Walsh phase after mono fold-down");
      laneInputs.reserve(instanceCount - 1);
      laneOutputs.reserve(instanceCount - 1);
      for (std::size_t index = 0; index < instanceCount - 1; ++index) {
        auto& lane = laneInputs.emplace_back(*input);
        const auto laneIndex = index + 1;
        for (std::size_t frame = 0; frame < lane.num_frames(); ++frame) {
          const float scale = t3k::a2LaneExcitationScale(laneIndex, frame, instanceCount,
                                                         completeA2Capture);
          for (auto& channel : lane.channels) channel[frame] *= scale;
        }
        laneOutputs.push_back(output);
      }
    }
    std::vector<Clock::duration> timings;
    struct CallbackDeadline {
      Clock::duration duration;
      Clock::duration startDelay;
      Clock::duration budget;
      Clock::duration slack;
    };
    std::vector<CallbackDeadline> deadlineTimings;
    pulp::midi::MidiBuffer midiIn, midiOut;
    const pulp::host::ParameterEventQueue parameters;
    const auto frameTime = [&](std::size_t frame, Clock::time_point origin) {
      const auto elapsed = std::chrono::duration<double>(static_cast<double>(frame) / input->sample_rate);
      return origin + std::chrono::duration_cast<Clock::duration>(elapsed);
    };
    if (prerollBlocks != 0) {
      pulp::audio::Buffer<float> silence(2, block), scratch(2, block);
      const auto inView = std::as_const(silence).view();
      auto outView = scratch.view();
      const auto prerollStart = Clock::now();
      for (unsigned i = 0; i < prerollBlocks; ++i) {
        if (paced) std::this_thread::sleep_until(frameTime(i * block, prerollStart));
        plugin->process(outView, inView, midiIn, midiOut, parameters, static_cast<int>(block));
        for (auto& extra : extraPlugins)
          extra->process(outView, inView, midiIn, midiOut, parameters, static_cast<int>(block));
      }
    }
    // Admission is a timed, non-burst measurement. A blocking or incomplete
    // diagnostic may still render audio, but it cannot produce an A2 claim.
    const bool measuredA2Realtime = paced && timingPath && !deadlineTelemetryPath.empty() &&
                                    !deadlineBurst;
    if (timingPath) timings.reserve(callbackCount);
    if (!deadlineTelemetryPath.empty()) deadlineTimings.reserve(callbackCount);
#if defined(__APPLE__)
    const ProcessSample before = metricsPath ? sampleProcess() : ProcessSample{};
#endif
    // The no-context HeadlessHost overload always selects offline processing.
    pulp::format::ProcessContext context;
    context.process_mode = paced ? pulp::format::ProcessMode::Realtime
                                 : pulp::format::ProcessMode::Offline;
    context.render_speed_hint = paced ? pulp::format::RenderSpeedHint::Realtime
                                      : pulp::format::RenderSpeedHint::FasterThanRealtime;
    // Sample this thread once outside the timed loop. No change to priority.
    const auto* renderThreadQos = shadowReport ? t3k::RenderShadowReport::renderQos() : "unavailable";
    const auto renderStart = Clock::now();
    std::size_t callbackOverruns = 0, scheduledDeadlineMisses = 0;
    Clock::duration maxCallbackStartDelay{}, maxCompletionLateness{};
    for (std::size_t frame = 0; frame < input->num_frames(); frame += block) {
      const auto callback = frame / block;
      // Pack 32 callbacks together after the GPU has reached steady state.
      // Return to the original clock immediately afterward.
      const auto scheduledStart = frameTime(frame, renderStart);
      const auto frames = std::min<std::size_t>(block, input->num_frames() - frame);
      if (paced && (!deadlineBurst || callback <= burstStart || callback >= burstEnd)) {
        const auto tailBudget = frames < block ? frameTime(frame + frames, renderStart) - scheduledStart
                                               : Clock::duration::zero();
        t3k::render::waitForCallback(scheduledStart, tailBudget, [] { return Clock::now(); },
                                     [](auto target) { std::this_thread::sleep_until(target); });
      }
      const float* in[] = {input->channels[0].data() + frame, input->channels[1].data() + frame};
      float* out[] = {output.channels[0].data() + frame, output.channels[1].data() + frame};
      const pulp::audio::BufferView<const float> inputView(in, 2, frames);
      pulp::audio::BufferView<float> outputView(out, 2, frames);
      const auto render = [&] {
        if (plugin)
          plugin->process(outputView, inputView, midiIn, midiOut, parameters, static_cast<int>(frames));
        else
          host->process(outputView, inputView, context);
        if (instanceCount > 1) {
          const auto processExtra = [&](std::size_t index, auto outLane, auto inLane) {
            if (plugin)
              extraPlugins[index]->process(outLane, inLane, midiIn, midiOut, parameters, static_cast<int>(frames));
            else
              extraHosts[index]->process(outLane, inLane, context);
          };
          float* scratch[] = {instanceScratch.channel(0).data(), instanceScratch.channel(1).data()};
          pulp::audio::BufferView<float> scratchView(scratch, 2, frames);
          if (laneOutputs.empty()) {
            for (std::size_t index = 0; index < instanceCount - 1; ++index) {
              if (slotOutputs.empty()) {
                processExtra(index, scratchView, inputView);
                continue;
              }
              float* own[] = {slotOutputs[index].channel(0).data(), slotOutputs[index].channel(1).data()};
              processExtra(index, pulp::audio::BufferView<float>(own, 2, frames), inputView);
            }
          } else {
            for (std::size_t index = 0; index < instanceCount - 1; ++index) {
              const auto& laneIn = laneInputs[index].channels;
              auto& laneOut = laneOutputs[index].channels;
              const float* laneRead[] = {laneIn[0].data() + frame, laneIn[1].data() + frame};
              float* laneWrite[] = {laneOut[0].data() + frame, laneOut[1].data() + frame};
              const pulp::audio::BufferView<const float> laneInputView(laneRead, 2, frames);
              pulp::audio::BufferView<float> laneOutputView(laneWrite, 2, frames);
              processExtra(index, laneOutputView, laneInputView);
            }
          }
        }
      };
      if (timingPath || paced) {
        const auto start = Clock::now();
        render();
        const auto finish = Clock::now();
        const auto duration = finish - start;
        if (timingPath) timings.push_back(duration);
        if (paced) {
          const auto deadline = frameTime(frame + frames, renderStart);
          if (!deadlineTelemetryPath.empty()) {
            const auto startDelay = start - scheduledStart;
            const auto budget = deadline - scheduledStart;
            deadlineTimings.push_back({duration, startDelay, budget,
                                       budget - startDelay - duration});
          }
          scheduledDeadlineMisses += finish > deadline;
          maxCallbackStartDelay = std::max(maxCallbackStartDelay, start - scheduledStart);
          maxCompletionLateness = std::max(maxCompletionLateness, finish - deadline);
        }
        if (duration > std::chrono::duration<double>(
                static_cast<double>(frames) / input->sample_rate))
          ++callbackOverruns;
      } else {
        render();
      }
      for (std::size_t index = 0; index < slotOutputs.size(); ++index)
        for (std::size_t channel = 0; channel < 2; ++channel) {
          const float* slot = slotOutputs[index].channel(channel).data();
          for (std::size_t sample = 0; sample < frames; ++sample) {
            const float difference = std::abs(slot[sample] - output.channels[channel][frame + sample]);
            if (!(difference <= slotDifference[index]))
              slotDifference[index] = std::isfinite(difference) ? difference : 1e9f;
          }
        }
    }
#if defined(__APPLE__)
    // Sampled first, so writing the thread report is not charged to the render.
    const ProcessSample after = metricsPath ? sampleProcess() : ProcessSample{};
    // After the timed loop and before release, so plug-in threads still exist.
    if (!threadReportPath.empty()) {
      std::ofstream file(threadReportPath);
      file << t3k::render::threadReport();
      if (!file) throw std::runtime_error("Could not write the thread report");
    }
    if (metricsPath) {
      std::ofstream file(metricsPath);
      file << "{\n";
      if (plugin) {
        const auto micros = [](Clock::duration elapsed) {
          return std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count();
        };
        file << "  \"plugin_load_us\": " << micros(pluginLoad) << ",\n"
             << "  \"plugin_state_restore_call_us\": " << micros(stateRestoreCall) << ",\n"
             << "  \"plugin_prepare_us\": " << micros(pluginPrepare) << ",\n"
             << "  \"plugin_instance_count\": " << pluginCount << ",\n"
             << "  \"plugin_load_total_us\": " << micros(pluginLoadTotal) << ",\n"
             << "  \"plugin_state_restore_total_us\": " << micros(stateRestoreTotal) << ",\n"
             << "  \"plugin_prepare_total_us\": " << micros(pluginPrepareTotal) << ",\n";
      }
      file
           << "  \"headless_instance_count\": " << headlessCount << ",\n"
           << "  \"render_process_cpu_us\": " << after.cpuUs - before.cpuUs << ",\n"
           << "  \"prerender_rss_bytes\": " << before.residentBytes << ",\n"
           << "  \"postrender_rss_bytes\": " << after.residentBytes << ",\n"
           << "  \"process_peak_rss_bytes\": " << after.peakResidentBytes << "\n}\n";
      if (!file) throw std::runtime_error("Could not write process metrics");
    }
#endif
    bool a2Renderer = false;
    std::string_view a2Role = "reference";
    if (paced) {
      const auto ns = [](Clock::duration elapsed) {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count();
      };
      std::cout << "scheduled_deadline_misses=" << scheduledDeadlineMisses
                << " max_callback_start_delay_ns=" << ns(maxCallbackStartDelay)
                << " max_completion_lateness_ns=" << ns(maxCompletionLateness) << '\n';
    }
    std::cout << "callback_overruns=" << callbackOverruns << '\n';
    if (host) {
      const auto* processor = static_cast<t3k::Processor*>(host->processor());
      const auto status = processor->gpuStatus();
      const bool a2Prepared = status.a2LiteStages + status.a2FullStages != 0;
      a2Renderer = completeA2Capture && a2Prepared;
      a2Role = status.requested ? "admission"
                                : (a2ControlRole == A2ControlRole::isolated ? "isolated" : "reference");
      if (a2Renderer)
        t3k::RenderShadowReport::writeA2Header(input->sample_rate, block, instanceCount, a2Role);
      std::cout << "host_rate=" << input->sample_rate
                << " total_latency_samples=" << processor->latency_samples()
                << " gpu_stages=" << status.gpuStages
                << " reference_chain_delay=" << referenceChainDelay;
      t3k::RenderShadowReport::writeA2(status);
      std::cout << '\n';
      if (instanceCount == 1)
        t3k::RenderShadowReport::writeA2Evidence(
            *processor, 0, status, measuredA2Realtime, completeA2Capture, input->sample_rate,
            referenceChainDelay, *input, output, a2ControlRole == A2ControlRole::isolated);
      // Worker ownership is a preparation fact. Emit it even when the final
      // callback was partial or admission evidence was not captured; those
      // gates describe the render, not which worker drove the prepared stage.
      if (a2Prepared && instanceCount == 1)
        t3k::RenderShadowReport::writeA2Worker(0, status);
      t3k::RenderShadowReport::writeEarlyCallbacks(status, 0);
      if (status.requested) {
        std::cout << "gpu_blocks=" << status.gpuBlocks << " fallback_blocks=" << status.fallbackBlocks
                  << " completed_blocks=" << status.completedBlocks
                  << " recovery_reason=" << static_cast<int>(status.recovery)
                  << " added_latency_samples=" << status.latencySamples;
        t3k::RenderShadowReport::writeProtection(status);
        std::cout << '\n';
        if (status.latencySamples == 0 && !status.problem.empty())
          std::cout << "GPU unavailable: " << status.problem << '\n';
        if (status.gpuStages > 0 && status.cpuStages > 0)
          std::cout << "GPU NAM stages=" << status.gpuStages << " CPU NAM stages=" << status.cpuStages
                    << ": " << status.problem << '\n';
      }
    }
    if (host && shadowReport) {
      t3k::RenderShadowReport::write(static_cast<const t3k::Processor&>(*host->processor()), 0, renderThreadQos);
      for (std::size_t i = 0; i < extraHosts.size(); ++i)
        t3k::RenderShadowReport::write(static_cast<const t3k::Processor&>(*extraHosts[i]->processor()),
                                      i + 1, renderThreadQos);
    }
    if (host && instanceCount > 1) {
      std::size_t gpuInstances = 0;
      uint64_t delivered = 0;
      uint64_t fallback = 0;
      uint64_t dropouts = 0, protectedCpu = 0;
      std::size_t instanceIndex = 0;
      const auto collect = [&](auto& instance) {
        const auto& processor = static_cast<const t3k::Processor&>(*instance.processor());
        const auto gpu = processor.gpuStatus();
        if (gpu.a2LiteStages + gpu.a2FullStages != 0)
          t3k::RenderShadowReport::writeA2Worker(instanceIndex, gpu);
        if (a2Renderer) {
          const auto& source = instanceIndex ? laneInputs[instanceIndex - 1] : *input;
          const auto& rendered = instanceIndex ? laneOutputs[instanceIndex - 1] : output;
          t3k::RenderShadowReport::writeA2Evidence(
              processor, instanceIndex, gpu, measuredA2Realtime, completeA2Capture,
              input->sample_rate, referenceChainDelay, source, rendered, false);
        }
        gpuInstances += gpu.gpuActive() && !gpu.dropoutBlocks && !gpu.hasEarlyCallback();
        delivered += gpu.gpuBlocks;
        fallback += gpu.fallbackBlocks;
        dropouts += gpu.dropoutBlocks;
        protectedCpu += gpu.protectedCpuBlocks;
        std::cout << "instance_gpu index=" << instanceIndex
                  << " stages=" << gpu.gpuStages
                  << " blocks=" << gpu.gpuBlocks
                  << " fallback=" << gpu.fallbackBlocks;
        if (gpu.a2LiteStages + gpu.a2FullStages)
          std::cout << " completed_blocks=" << gpu.completedBlocks;
        t3k::RenderShadowReport::writeProtection(gpu);
        t3k::RenderShadowReport::writeA2(gpu);
        std::cout << '\n';
        if (instanceIndex) t3k::RenderShadowReport::writeEarlyCallbacks(gpu, instanceIndex);
        ++instanceIndex;
      };
      collect(*host);
      for (auto& extra : extraHosts) collect(*extra);
      std::cout << "instances=" << instanceCount << " gpu_instances=" << gpuInstances
                << " total_gpu_blocks=" << delivered << " total_fallback_blocks=" << fallback
                << " callback_overruns=" << callbackOverruns;
      t3k::writeAggregateProtection(std::cout, dropouts, protectedCpu);
      std::cout << '\n';
      for (auto& extra : extraHosts) extra->release();
    }
    if (plugin && instanceCount > 1) {
      std::cout << "vst3_instances=" << pluginCount << " callback_overruns=" << callbackOverruns << '\n';
      for (std::size_t index = 0; index < slotDifference.size(); ++index)
        std::cout << "vst3_slot index=" << index + 1
                  << " latency_samples=" << extraPlugins[index]->latency_samples()
                  << " max_difference=" << slotDifference[index] << '\n';
    }
    for (auto& extra : extraPlugins) extra->release();
    if (plugin) {
      plugin->release();
      plugin.reset();
    } else {
      host->release();
    }
    host.reset();
    if (tracing && !pulp::runtime::Tracing::stop().ok)
      throw std::runtime_error("Could not save the GPU trace");
    if (!pulp::audio::write_wav_file(argv[3], output, pulp::audio::WavBitDepth::Float32))
      throw std::runtime_error("Could not write the render");
    for (std::size_t index = 0; index < laneOutputs.size(); ++index) {
      const auto path = laneOutputPrefix.string() + "-" + std::to_string(index + 2) + ".wav";
      if (!pulp::audio::write_wav_file(path, laneOutputs[index], pulp::audio::WavBitDepth::Float32))
        throw std::runtime_error("Could not write lane render: " + path);
    }
    const bool bufferA2Timing = t3k::shouldBufferA2Timing(a2Renderer, measuredA2Realtime);
    if (timingPath) {
      std::ostringstream bytes;
      std::ofstream file(timingPath, std::ios::binary);
      for (const auto elapsed : timings) {
        const auto value = std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count();
        file << value << '\n';
        if (bufferA2Timing) bytes << value << '\n';
      }
      file.flush();
      if (!file) throw std::runtime_error("Could not write callback timings");
      file.close();
      if (!file) throw std::runtime_error("Could not close callback timings");
      if (bufferA2Timing) {
        const auto serialized = bytes.str();
        const auto timingDigest = pulp::runtime::sha256_hex(
            reinterpret_cast<const std::uint8_t*>(serialized.data()), serialized.size());
        std::cout << "a2_timing_trace role=" << a2Role
                  << " callback_count=" << timings.size()
                  << " timing_sha256=" << timingDigest;
      }
    }
    if (!deadlineTelemetryPath.empty()) {
      std::ostringstream bytes;
      std::ofstream file(deadlineTelemetryPath, std::ios::binary);
      for (const auto& timing : deadlineTimings) {
        const auto duration = std::chrono::duration_cast<std::chrono::nanoseconds>(timing.duration).count();
        const auto start = std::chrono::duration_cast<std::chrono::nanoseconds>(timing.startDelay).count();
        const auto budget = std::chrono::duration_cast<std::chrono::nanoseconds>(timing.budget).count();
        const auto slack = std::chrono::duration_cast<std::chrono::nanoseconds>(timing.slack).count();
        file << duration << ' ' << start << ' ' << budget << ' ' << slack << '\n';
        if (bufferA2Timing)
          bytes << duration << ' ' << start << ' ' << budget << ' ' << slack << '\n';
      }
      file.flush();
      if (!file) throw std::runtime_error("Could not write deadline telemetry");
      file.close();
      if (!file) throw std::runtime_error("Could not close deadline telemetry");
      if (bufferA2Timing) {
        const auto serialized = bytes.str();
        const auto deadlineDigest = pulp::runtime::sha256_hex(
            reinterpret_cast<const std::uint8_t*>(serialized.data()), serialized.size());
        std::cout << " deadline_sha256=" << deadlineDigest << '\n';
      }
    }
    return 0;
  } catch (const std::exception& error) {
    if (canDiagnose) std::cerr << error.what() << '\n';
    return 1;
  }
}
