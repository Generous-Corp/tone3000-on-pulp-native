#pragma once

// Four independent TONE3000 processors inside one app process.
//
// This is the opt-in "four lane" Standalone. One pulp::format::Processor
// (this class) is what StandaloneApp, or a HeadlessHost, sees. It owns four
// distinct t3k::Processor objects, each with its own StateStore parameters,
// rig, histories and A2 stage, and drives them from one device callback
// through StandaloneLanes. The four lanes share one process and therefore
// one A2 GPU owner (the process-wide GPU lease), which is exactly the
// arrangement the four-instance Standalone A2 cells require.
//
// Audio routing, stated plainly:
//   * Every lane receives the same device input, unless a qualification
//     capture is running. During a capture every lane instead receives its
//     own deterministic path of an explicit fixture (see A2LaneAudio.hpp),
//     so that the four excitations are distinct.
//   * Lane outputs are kept separate and are never mixed. The device hears
//     exactly one lane, the "heard lane", which is also the lane the editor
//     is bound to. The other three lanes are processed and captured but are
//     silent at the device.
//   * Nothing here relaxes any verifier check and nothing is synthesized.

#include "A2LaneAudio.hpp"
#include "Processor.hpp"
#include "StandaloneLanes.hpp"

#include <pulp/format/runtime_context.hpp>
#include <pulp/runtime/crypto.hpp>
#include <pulp/state/store.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <span>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace t3k {

// Embedded in the Standalone executable and printed by --a2-lanes-support.
// The release preflight looks for exactly this string in the installed
// module before it stops blocking the four-instance Standalone tier cells.
inline constexpr char quadLanesMarker[] = "tone3000.standalone-quad-lanes.v1";

inline std::uint32_t currentProcessId() noexcept {
#if defined(_WIN32)
  return static_cast<std::uint32_t>(_getpid());
#else
  return static_cast<std::uint32_t>(::getpid());
#endif
}

// Positive, never reused inside a process, stable for the life of a lane.
inline std::uint32_t nextProcessorId() noexcept {
  static std::atomic<std::uint32_t> counter{0};
  return counter.fetch_add(1, std::memory_order_relaxed) + 1;
}

class QuadProcessor final : public pulp::format::Processor {
  using Lane = ::t3k::Processor;  // Inside this class, a bare Processor is the base class.
public:
  static constexpr std::size_t laneCount = StandaloneLanes::count;
  using Recorder = A2LaneAudioRecorder;

  struct Options {
    // The lane the editor is bound to and the only lane the device hears.
    std::size_t heardLane = 0;
  };

  QuadProcessor() : QuadProcessor(Options{}) {}
  explicit QuadProcessor(Options options) : heardLane_(options.heardLane < laneCount ? options.heardLane : 0) {
    for (std::size_t lane = 0; lane < laneCount; ++lane) {
      const bool heard = lane == heardLane_;
      // Only the heard lane, which owns the editor, keeps the editor preference file.
      lanes_[lane] = heard ? std::make_unique<Lane>() : std::make_unique<Lane>(std::string{});
      processorIds_[lane] = nextProcessorId();
    }
  }

  ~QuadProcessor() override { stopCaptureServices(); }

  // ---- identity ----------------------------------------------------------
  static std::uint32_t processId() noexcept { return currentProcessId(); }
  std::size_t heardLane() const noexcept { return heardLane_; }
  std::uint32_t processorId(std::size_t lane) const noexcept { return lane < laneCount ? processorIds_[lane] : 0; }
  Lane& lane(std::size_t index) noexcept { return *lanes_[index < laneCount ? index : heardLane_]; }
  const Lane& lane(std::size_t index) const noexcept { return *lanes_[index < laneCount ? index : heardLane_]; }
  Lane& editorLane() noexcept { return *lanes_[heardLane_]; }

  bool ready() const noexcept { return lanesReady_.load(std::memory_order_acquire); }
  double sampleRate() const noexcept { return sampleRate_; }

  // ---- control-thread conveniences for all lanes ---------------------------
  // Choose A2 Lite or Full in a lane's model block, from that model's own
  // selectable tiers. False when the lane has no A2 model with a tier choice.
  bool selectTier(std::size_t index, bool full) {
    auto& processor = lane(index);
    const auto options = processor.blockTierOptions(0);
    auto settings = processor.blockSettings(0);
    if (!options || !options->a2 || !settings) return false;
    settings->modelSize = options->sizeFor(full);
    return processor.setBlockSettings(0, *settings);
  }

  void setGpuRequested(bool requested) {
    for (auto& processor : lanes_) processor->setGpuRequested(requested);
  }

  // ---- pulp::format::Processor --------------------------------------------
  pulp::format::PluginDescriptor descriptor() const override {
    auto result = lanes_[heardLane_]->descriptor();
    // StandaloneLanes runs stereo in, stereo out only.
    result.supported_bus_layouts = {{{2}, {2}, "Stereo"}};
    return result;
  }

  void define_parameters(pulp::state::StateStore& store) override {
    // The heard lane uses the host's store, so the editor and host automation
    // drive it. Every other lane has its own store and parameters.
    for (std::size_t index = 0; index < laneCount; ++index) {
      auto& processor = *lanes_[index];
      auto* target = &store;
      if (index != heardLane_) {
        stores_[index] = std::make_unique<pulp::state::StateStore>();
        target = stores_[index].get();
      }
      processor.set_state_store(target);
      if (has_runtime_context()) processor.set_runtime_context(runtime_context());
      processor.define_parameters(*target);
    }
  }

  void prepare(const pulp::format::PrepareContext& context) override {
    stopCaptureServices();
    lanesReady_.store(false, std::memory_order_release);
    for (auto& processor : lanes_) processor->prepare(context);
    Lane* pointers[laneCount];
    for (std::size_t i = 0; i < laneCount; ++i) pointers[i] = lanes_[i].get();
    lanesReady_.store(lanes_host_.prepare({pointers[0], pointers[1], pointers[2], pointers[3]}, context),
                      std::memory_order_release);
    sampleRate_ = context.sample_rate;
    maxFrames_ = context.max_buffer_size;
    captureMode_.store(CaptureMode::idle, std::memory_order_relaxed);
    recorder_.clear();
  }

  void release() override {
    stopCaptureServices();
    lanesReady_.store(false, std::memory_order_release);
    lanes_host_.clear();
    recorder_.clear();
    captureMode_.store(CaptureMode::idle, std::memory_order_relaxed);
    for (auto& processor : lanes_) processor->release();
  }

  int latency_samples() const override { return lanes_[heardLane_]->latency_samples(); }
  bool wants_sample_accurate_parameters() const override { return false; }
  std::vector<std::uint8_t> serialize_plugin_state() const override {
    return lanes_[heardLane_]->serialize_plugin_state();
  }
  bool deserialize_plugin_state(std::span<const std::uint8_t> bytes) override {
    return lanes_[heardLane_]->deserialize_plugin_state(bytes);
  }

  void process(pulp::audio::BufferView<float>& output, const pulp::audio::BufferView<const float>& input,
               pulp::midi::MidiBuffer&, pulp::midi::MidiBuffer&,
               const pulp::format::ProcessContext& context) override {
    output.clear();
    if (!lanesReady_.load(std::memory_order_acquire) || input.num_channels() != 2 || output.num_channels() != 2 ||
        input.num_samples() != output.num_samples() || !input.has_valid_channels())
      return;

    StandaloneLanes::Inputs inputs{input, input, input, input};
    auto mode = captureMode_.load(std::memory_order_acquire);
    if (mode == CaptureMode::armed &&
        nowNs() >= captureEarliestNs_.load(std::memory_order_relaxed)) {
      // captureMode_ is only written by control while idle or finished and by this
      // thread here, so a relaxed-free exchange is not needed.
      captureCallback_ = 0;
      captureMode_.store(CaptureMode::running, std::memory_order_release);
      mode = CaptureMode::running;
    }
    const bool capturing = mode == CaptureMode::running;
    if (capturing && !recorder_.inputViews(captureCallback_, inputs)) {
      captureMode_.store(CaptureMode::finished, std::memory_order_release);
      return;
    }

    if (!lanes_host_.process(inputs, context)) {
      if (capturing) {
        // A failed callback is recorded as such, never skipped or replaced.
        StandaloneLanes::Inputs none{};
        (void)recorder_.write(captureCallback_, inputs, none);
        advanceCapture();
      }
      return;
    }
    StandaloneLanes::Inputs outputs{};
    for (std::size_t i = 0; i < laneCount; ++i) outputs[i] = lanes_host_.output(i);
    if (capturing) {
      (void)recorder_.write(captureCallback_, inputs, outputs);
      advanceCapture();
    }
    const auto& heard = outputs[heardLane_];
    if (heard.num_channels() == 2 && heard.num_samples() == output.num_samples())
      for (std::size_t channel = 0; channel < 2; ++channel)
        std::copy_n(heard.channel_ptr(channel), heard.num_samples(), output.channel_ptr(channel));
  }

  // ---- qualification capture ----------------------------------------------
  // Control thread only. The fixture is already decoded, at the host rate,
  // and owned here. prepare() (audio stopped) makes it available.
  // fileSha256 is the SHA-256 of the fixture file bytes as loaded. It is carried
  // into the evidence so a reviewer can chain original, derived fixture and lanes.
  bool setCaptureFixture(std::vector<float> left, std::vector<float> right, std::string fileSha256 = {}) {
    if (captureMode_.load(std::memory_order_acquire) == CaptureMode::running ||
        captureMode_.load(std::memory_order_acquire) == CaptureMode::armed)
      return false;
    fixtureLeft_ = std::move(left);
    fixtureRight_ = std::move(right);
    fixtureSha256_ = std::move(fileSha256);
    return true;
  }

  // Control thread, after prepare(). Allocates the recorder (audio stopped is not
  // required: the recorder is not reachable from the callback until it is armed).
  bool prepareCapture() {
    const auto mode = captureMode_.load(std::memory_order_acquire);
    if (!lanesReady_.load(std::memory_order_acquire) || mode == CaptureMode::armed || mode == CaptureMode::running) return false;
    recorder_.clear();
    captureMode_.store(CaptureMode::idle, std::memory_order_release);
    return recorder_.prepare({fixtureLeft_, fixtureRight_},
                             {static_cast<std::uint32_t>(sampleRate_), static_cast<std::uint32_t>(maxFrames_),
                              static_cast<std::uint32_t>(laneCount)});
  }

  // Arm all four processors' own callback windows and the audio recorder for
  // the same callback. Returns false, with nothing left armed, otherwise.
  bool armCapture(std::uint64_t earliestNs) { return arm(earliestNs, true); }

  // Audio only: the same recorder without the processors' callback windows
  // (which exist only for a lane on the A2 GPU). Its result is never complete,
  // because its windows are absent, so it cannot stand in for a GPU capture.
  bool armAudioCapture(std::uint64_t earliestNs) { return arm(earliestNs, false); }

  // Audio thread's view of each lane's last block, until the next callback.
  pulp::audio::BufferView<const float> laneOutput(std::size_t index) const noexcept {
    return lanes_host_.output(index);
  }

  bool captureFinished() const noexcept {
    return captureMode_.load(std::memory_order_acquire) == CaptureMode::finished;
  }
  bool captureActive() const noexcept {
    const auto mode = captureMode_.load(std::memory_order_acquire);
    return mode == CaptureMode::armed || mode == CaptureMode::running;
  }

  struct LaneResult {
    std::size_t index = 0;
    std::uint32_t processorId = 0;
    std::unique_ptr<Lane::A2Capture> capture;
    // Copies of the recorded audio, planar left then right, per lane.
    std::vector<float> input, output;
  };
  struct CaptureResult {
    std::uint32_t processId = 0;
    std::uint32_t sampleRate = 0;
    std::uint32_t blockFrames = 0;
    std::string fixtureSha256;  // Empty when the caller did not supply it.
    std::size_t fixtureFrames = 0;
    std::size_t callbacks = 0;
    // Recorder finished with every callback valid, and every lane's own window
    // covered the same callbacks at the same time.
    bool complete = false, recorderValid = false, windowsAligned = false;
    std::vector<LaneResult> lanes;
  };

  // Control thread. Only a finished capture is returned. A capture in progress
  // is never read or cancelled: the recorder belongs to the audio thread until
  // it finishes, or until prepare() or release() stops the audio.
  std::optional<CaptureResult> takeCapture() {
    // The audio thread has released the recorder once it publishes finished.
    if (captureMode_.load(std::memory_order_acquire) != CaptureMode::finished) return std::nullopt;
    recorder_.stopWriting();
    const auto status = recorder_.status();
    CaptureResult result;
    result.processId = processId();
    result.sampleRate = status.sampleRate;
    result.blockFrames = static_cast<std::uint32_t>(status.blockFrames);
    result.callbacks = status.callbacks;
    result.fixtureSha256 = fixtureSha256_;
    result.fixtureFrames = fixtureLeft_.size();
    result.recorderValid = status.valid;
    result.complete = status.complete;
    for (std::size_t i = 0; i < laneCount; ++i) {
      LaneResult row;
      row.index = i;
      row.processorId = processorIds_[i];
      row.capture = lanes_[i]->takeA2Capture(true);
      copyPlanar(recorder_.capturedInput(i), row.input);
      copyPlanar(recorder_.capturedOutput(i), row.output);
      result.lanes.push_back(std::move(row));
    }
    result.windowsAligned = windowsAligned(result);
    result.complete = result.complete && result.windowsAligned && result.recorderValid;
    captureMode_.store(CaptureMode::idle, std::memory_order_release);
    return result;
  }

  // Write per-lane input and output recordings (32-bit float stereo WAV) and
  // one JSON evidence file. Returns the path of the JSON file, or nothing.
  // The JSON is raw app-side evidence. It is not a live-a2-capture record and
  // does not carry a host schedule: that is supplied independently.
  static std::optional<std::filesystem::path> writeEvidence(const CaptureResult& result,
                                                             const std::filesystem::path& directory) {
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    if (error) return std::nullopt;
    std::ostringstream json;
    json << "{\n  \"schema\": \"tone3000.standalone-lane-evidence.v1\",\n"
         << "  \"marker\": \"" << quadLanesMarker << "\",\n"
         << "  \"process_id\": " << result.processId << ",\n"
         << "  \"sample_rate\": " << result.sampleRate << ",\n"
         << "  \"block_size\": " << result.blockFrames << ",\n"
         << "  \"fixture_sha256\": \"" << result.fixtureSha256 << "\",\n"
         << "  \"fixture_frames\": " << result.fixtureFrames << ",\n"
         << "  \"callback_count\": " << result.callbacks << ",\n"
         << "  \"frames\": " << result.callbacks * result.blockFrames << ",\n"
         << "  \"complete\": " << (result.complete ? "true" : "false") << ",\n"
         << "  \"recorder_valid\": " << (result.recorderValid ? "true" : "false") << ",\n"
         << "  \"windows_aligned\": " << (result.windowsAligned ? "true" : "false") << ",\n"
         << "  \"lanes\": [\n";
    for (std::size_t i = 0; i < result.lanes.size(); ++i) {
      const auto& lane = result.lanes[i];
      const auto stem = "lane-" + std::to_string(lane.index);
      const auto input = directory / (stem + "-input.wav");
      const auto output = directory / (stem + "-output.wav");
      if (!writeWav(input, lane.input, result.sampleRate) || !writeWav(output, lane.output, result.sampleRate))
        return std::nullopt;
      json << "    {\"index\": " << lane.index << ", \"processor_id\": " << lane.processorId
           << ", \"process_id\": " << result.processId
           << ", \"path_offset_frames\": " << Recorder::pathOffset(lane.index)
           << ", \"path_gain\": " << Recorder::pathGain(lane.index)
           << ", \"input_file\": \"" << input.filename().string() << "\""
           << ", \"input_sha256\": \"" << fileSha256(input) << "\""
           << ", \"output_file\": \"" << output.filename().string() << "\""
           << ", \"output_sha256\": \"" << fileSha256(output) << "\"";
      if (lane.capture) {
        const auto& capture = *lane.capture;
        json << ", \"model_id\": \"" << capture.modelId << "\", \"model_sha256\": \"" << capture.modelSha256
             << "\", \"selected_child_index\": " << capture.child
             << ", \"added_latency_samples\": " << capture.addedLatency
             << ", \"reported_latency_samples\": " << capture.reportedLatency
             << ", \"single_rig\": " << (capture.singleRig ? "true" : "false");
        if (capture.timing) {
          const auto& window = *capture.timing;
          json << ", \"window_callbacks\": " << window.count << ", \"window_target\": " << window.target;
          if (window.count) {
            const auto& first = window.blocks[0];
            const auto& last = window.blocks[window.count - 1];
            json << ", \"initial_gpu_blocks\": " << first.before.gpuBlocks
                 << ", \"final_gpu_blocks\": " << last.after.gpuBlocks
                 << ", \"fallback_blocks\": " << (last.after.fallbackBlocks - first.before.fallbackBlocks)
                 << ", \"first_start_ns\": " << first.startNs
                 << ", \"callback_start_ns\": [";
            for (std::size_t k = 0; k < window.count; ++k)
              json << (k ? "," : "") << window.blocks[k].startNs;
            json << "], \"callback_end_ns\": [";
            for (std::size_t k = 0; k < window.count; ++k)
              json << (k ? "," : "") << window.blocks[k].endNs;
            json << "]";
          }
        }
      }
      json << "}" << (i + 1 < result.lanes.size() ? "," : "") << "\n";
    }
    json << "  ]\n}\n";
    const auto path = directory / "lane-evidence.json";
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    const auto text = json.str();
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!file) return std::nullopt;
    return path;
  }

private:
  bool arm(std::uint64_t earliestNs, bool windows) {
    if (!lanesReady_.load(std::memory_order_acquire) || !recorder_.prepared() || !earliestNs ||
        captureMode_.load(std::memory_order_acquire) != CaptureMode::idle)
      return false;
    std::size_t armed = 0;
    for (; windows && armed < laneCount; ++armed)
      if (!lanes_[armed]->armA2Capture(earliestNs)) break;
    if ((windows && armed != laneCount) || !recorder_.startWriting()) {
      for (std::size_t i = 0; i < armed; ++i) (void)lanes_[i]->takeA2Capture(true);
      return false;
    }
    captureEarliestNs_.store(earliestNs, std::memory_order_relaxed);
    captureMode_.store(CaptureMode::armed, std::memory_order_release);
    return true;
  }

  enum class CaptureMode : std::uint8_t { idle, armed, running, finished };

  static std::uint64_t nowNs() noexcept {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
  }

  void advanceCapture() noexcept {
    if (++captureCallback_ >= recorder_.status().capacityCallbacks)
      captureMode_.store(CaptureMode::finished, std::memory_order_release);
  }

  static void copyPlanar(const pulp::audio::BufferView<const float>& view, std::vector<float>& destination) {
    destination.clear();
    if (view.num_channels() != 2 || !view.num_samples()) return;
    destination.reserve(view.num_samples() * 2);
    for (std::size_t channel = 0; channel < 2; ++channel)
      destination.insert(destination.end(), view.channel_ptr(channel), view.channel_ptr(channel) + view.num_samples());
  }

  // Every lane's own processor window must hold the same callbacks: same count,
  // and at each index the four start times lie within one callback period.
  static bool windowsAligned(const CaptureResult& result) {
    if (result.sampleRate == 0 || result.blockFrames == 0 || result.lanes.size() != laneCount) return false;
    const auto period = static_cast<std::uint64_t>(result.blockFrames) * 1'000'000'000ull / result.sampleRate;
    const a2::CallbackWindow::Window* first = nullptr;
    for (const auto& lane : result.lanes) {
      if (!lane.capture || !lane.capture->timing || lane.capture->timing->count != result.callbacks) return false;
      if (!lane.capture->singleRig) return false;
      if (!first) first = lane.capture->timing.get();
    }
    for (std::size_t k = 0; k < result.callbacks; ++k) {
      std::uint64_t low = UINT64_MAX, high = 0;
      for (const auto& lane : result.lanes) {
        const auto start = lane.capture->timing->blocks[k].startNs;
        low = std::min(low, start);
        high = std::max(high, start);
      }
      if (high - low >= period) return false;
    }
    return true;
  }

  static bool writeWav(const std::filesystem::path& path, const std::vector<float>& planar, std::uint32_t rate) {
    if (planar.empty() || planar.size() % 2) return false;
    const auto frames = planar.size() / 2;
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    const auto put32 = [&](std::uint32_t value) {
      const char bytes[4] = {static_cast<char>(value), static_cast<char>(value >> 8), static_cast<char>(value >> 16),
                             static_cast<char>(value >> 24)};
      file.write(bytes, 4);
    };
    const auto put16 = [&](std::uint16_t value) {
      const char bytes[2] = {static_cast<char>(value), static_cast<char>(value >> 8)};
      file.write(bytes, 2);
    };
    const auto dataBytes = static_cast<std::uint32_t>(frames * 2 * sizeof(float));
    file.write("RIFF", 4);
    put32(36 + dataBytes);
    file.write("WAVEfmt ", 8);
    put32(16);
    put16(3);  // IEEE float
    put16(2);
    put32(rate);
    put32(rate * 2 * 4);
    put16(8);
    put16(32);
    file.write("data", 4);
    put32(dataBytes);
    for (std::size_t frame = 0; frame < frames; ++frame)
      for (std::size_t channel = 0; channel < 2; ++channel) {
        const float value = planar[channel * frames + frame];
        std::uint32_t bits;
        std::memcpy(&bits, &value, sizeof bits);
        put32(bits);
      }
    return static_cast<bool>(file);
  }

  static std::string fileSha256(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    const std::vector<char> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    return pulp::runtime::sha256_hex(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size());
  }

  void stopCaptureServices() noexcept {
    const auto mode = captureMode_.load(std::memory_order_acquire);
    if (mode == CaptureMode::armed || mode == CaptureMode::running) {
      captureMode_.store(CaptureMode::idle, std::memory_order_release);
      for (auto& processor : lanes_) (void)processor->takeA2Capture(true);
    }
  }

  std::size_t heardLane_ = 0;
  std::array<std::unique_ptr<Lane>, laneCount> lanes_;
  std::array<std::unique_ptr<pulp::state::StateStore>, laneCount> stores_;
  std::array<std::uint32_t, laneCount> processorIds_{};
  StandaloneLanes lanes_host_;
  std::atomic<bool> lanesReady_{false};
  double sampleRate_ = 0;
  int maxFrames_ = 0;

  Recorder recorder_;
  std::vector<float> fixtureLeft_, fixtureRight_;
  std::string fixtureSha256_;
  std::atomic<CaptureMode> captureMode_{CaptureMode::idle};
  std::atomic<std::uint64_t> captureEarliestNs_{0};
  std::size_t captureCallback_ = 0;  // audio thread only while running
};

}  // namespace t3k
