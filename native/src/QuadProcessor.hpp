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

#include <pulp/audio/audio_file.hpp>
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
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#if defined(__APPLE__)
#include <mach/mach_time.h>
#endif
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

  // The qualification worker, if any, is joined before anything it touches goes away.
  ~QuadProcessor() override {
    stopWorker();
    stopCaptureServices();
  }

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
    stopWorker();
    stopCaptureServices();
    lanesReady_.store(false, std::memory_order_release);
    for (auto& processor : lanes_) processor->prepare(context);
    Lane* pointers[laneCount];
    for (std::size_t i = 0; i < laneCount; ++i) pointers[i] = lanes_[i].get();
    lanesReady_.store(lanes_host_.prepare({pointers[0], pointers[1], pointers[2], pointers[3]}, context),
                      std::memory_order_release);
    sampleRate_ = context.sample_rate;
    observedFrames_.store(0, std::memory_order_relaxed);
    framesVaried_.store(false, std::memory_order_relaxed);
    callbacksSeen_.store(0, std::memory_order_relaxed);
    captureMode_.store(CaptureMode::idle, std::memory_order_relaxed);
    recorder_.clear();
    entries_.clear();
    if (qualified_ && lanesReady_.load(std::memory_order_acquire)) startWorker();
  }

  void release() override {
    // Join the worker while audio is stopped, then tear down what it used.
    stopWorker();
    stopCaptureServices();
    lanesReady_.store(false, std::memory_order_release);
    lanes_host_.clear();
    recorder_.clear();
    entries_.clear();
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
    observe(static_cast<std::uint32_t>(output.num_samples()));
    if (!lanesReady_.load(std::memory_order_acquire) || input.num_channels() != 2 || output.num_channels() != 2 ||
        input.num_samples() != output.num_samples() || !input.has_valid_channels())
      return;

    StandaloneLanes::Inputs inputs{input, input, input, input};
    auto mode = captureMode_.load(std::memory_order_acquire);
    std::uint64_t stamp = 0;
    if (mode == CaptureMode::armed || mode == CaptureMode::running) {
      // One clock reading per callback, shared by every lane's own window, so
      // the windows and the recorder start at the same callback.
      stamp = nowNs();
      if (mode == CaptureMode::armed && stamp >= captureEarliestNs_.load(std::memory_order_relaxed)) {
        captureCallback_ = 0;
        captureMode_.store(CaptureMode::running, std::memory_order_release);
        mode = CaptureMode::running;
      }
    }
    if (stamp || stampSet_) {
      for (auto& lane : lanes_) lane->setCaptureEntryStamp(stamp);
      stampSet_ = stamp != 0;
    }
    const bool capturing = mode == CaptureMode::running;
    if (capturing) {
      if (captureCallback_ < entries_.size())
        entries_[captureCallback_] = {stamp, machTicks(), context.host_time_ns,
                                      static_cast<std::uint32_t>(output.num_samples()),
                                      context.has_transport(pulp::format::TransportField::HostTime)};
      if (!recorder_.inputViews(captureCallback_, inputs)) {
        captureMode_.store(CaptureMode::finished, std::memory_order_release);
        return;
      }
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
  // The callback size the device actually delivers, seen since prepare(). Zero
  // until a callback arrives. The prepare maximum is not it: Pulp sizes that for
  // the largest block a device may ever pull (at least 4096).
  std::uint32_t observedBlockFrames() const noexcept { return observedFrames_.load(std::memory_order_acquire); }
  bool blockFramesVaried() const noexcept { return framesVaried_.load(std::memory_order_acquire); }
  std::uint32_t callbacksSeen() const noexcept { return callbacksSeen_.load(std::memory_order_relaxed); }

  // Control thread only. The fixture is already decoded, at the host rate,
  // and owned here. fileSha256 is the SHA-256 of the fixture file bytes as
  // loaded, carried into the evidence so a reviewer can chain original,
  // derived fixture and lanes.
  bool setCaptureFixture(std::vector<float> left, std::vector<float> right, std::string fileSha256 = {}) {
    if (captureActive()) return false;
    fixtureLeft_ = std::move(left);
    fixtureRight_ = std::move(right);
    fixtureSha256_ = std::move(fileSha256);
    return true;
  }

  // Why the last prepareCapture() or armCapture() said no.
  std::string lastRefusal() const {
    std::lock_guard lock(statusMutex_);
    return refusal_;
  }

  // Control thread, after prepare() and after callbacks have arrived. Sizes the
  // recorder from the callback size the device delivers and refuses, with a
  // reason, a size the recorder cannot hold (32, 64 or 128 frames only) or one
  // that has varied.
  bool prepareCapture() {
    if (captureActive()) return refuse("a capture is already armed or running");
    if (!lanesReady_.load(std::memory_order_acquire)) return refuse("the lanes are not prepared");
    const auto frames = observedFrames_.load(std::memory_order_acquire);
    if (!frames) return refuse("no audio callback has arrived yet");
    if (framesVaried_.load(std::memory_order_acquire))
      return refuse("the device callback size varies, and a capture needs one fixed size");
    if (frames != 32 && frames != 64 && frames != 128)
      return refuse("the device callback size is " + std::to_string(frames) + " frames, not 32, 64 or 128");
    captureMode_.store(CaptureMode::idle, std::memory_order_release);
    recorder_.clear();
    if (!recorder_.prepare({fixtureLeft_, fixtureRight_},
                           {static_cast<std::uint32_t>(sampleRate_), frames, static_cast<std::uint32_t>(laneCount)})) {
      entries_.clear();
      return refuse("the fixture is missing, too short, silent, or the rate is not 44.1, 48 or 96 kHz");
    }
    entries_.assign(recorder_.status().capacityCallbacks, EntryRow{});
    return true;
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

  // One callback as the app saw it on entry. steadyNs is the observed entry
  // time, never a scheduled start. hostTimeNs is the host's own value as given
  // and hostTimeValid its validity flag. The Standalone never sets either.
  struct EntryRow {
    std::uint64_t steadyNs = 0, machTicks = 0;
    std::int64_t hostTimeNs = 0;
    std::uint32_t frames = 0;
    bool hostTimeValid = false;
  };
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
    std::uint32_t machNumer = 0, machDenom = 0;  // mach_timebase_info, 0 when not on macOS.
    bool framesVaried = false, recorderComplete = false;
    // complete is evaluate()'s verdict: recorder valid, every callback present, every lane's own
    // window exactly the recorded callbacks, and no fallback, protected CPU delivery, dropout or
    // discontinuity, and GPU progress on every lane. reasons says why not.
    bool complete = false, recorderValid = false, windowsAligned = false;
    std::vector<std::string> reasons;
    std::vector<EntryRow> entries;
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
    result.recorderComplete = status.complete;
    result.framesVaried = framesVaried_.load(std::memory_order_acquire);
    result.entries.assign(entries_.begin(),
                          entries_.begin() + static_cast<std::ptrdiff_t>(std::min(entries_.size(), status.callbacks)));
#if defined(__APPLE__)
    mach_timebase_info_data_t timebase{};
    mach_timebase_info(&timebase);
    result.machNumer = timebase.numer;
    result.machDenom = timebase.denom;
#endif
    for (std::size_t i = 0; i < laneCount; ++i) {
      LaneResult row;
      row.index = i;
      row.processorId = processorIds_[i];
      row.capture = lanes_[i]->takeA2Capture(true);
      copyPlanar(recorder_.capturedInput(i), row.input);
      copyPlanar(recorder_.capturedOutput(i), row.output);
      result.lanes.push_back(std::move(row));
    }
    evaluate(result);
    for (auto& lane : lanes_) lane->setCaptureEntryStamp(0);
    captureMode_.store(CaptureMode::idle, std::memory_order_release);
    return result;
  }

  // Decide completeness from the raw rows alone. Host time is recorded, never judged:
  // the Standalone supplies none, and a capture must not depend on it. The schedule and
  // deadlines belong to the capture producer.
  static void evaluate(CaptureResult& result) {
    result.reasons.clear();
    const auto no = [&](std::string message) { result.reasons.push_back(std::move(message)); };
    result.windowsAligned = true;
    if (!result.recorderValid) no("the audio recorder saw an invalid, missing or misordered callback");
    if (!result.recorderComplete || result.callbacks == 0) no("fewer callbacks were recorded than the window needs");
    if (result.framesVaried) no("the device callback size varied");
    if (result.lanes.size() != laneCount) no("the capture does not hold four lanes");
    if (result.entries.size() != result.callbacks) no("observed entry times are missing");
    for (std::size_t j = 0; j < result.entries.size(); ++j) {
      const auto& row = result.entries[j];
      if (row.frames != result.blockFrames) {
        no("callback " + std::to_string(j) + " had " + std::to_string(row.frames) + " frames, not " +
           std::to_string(result.blockFrames));
        break;
      }
    }
    for (std::size_t j = 1; j < result.entries.size(); ++j)
      if (result.entries[j].steadyNs <= result.entries[j - 1].steadyNs ||
          result.entries[j].machTicks < result.entries[j - 1].machTicks) {
        no("observed entry time does not increase at callback " + std::to_string(j));
        break;
      }
    for (const auto& lane : result.lanes) {
      const auto name = "lane " + std::to_string(lane.index) + " ";
      if (!lane.capture || !lane.capture->timing) {
        no(name + "has no callback window");
        result.windowsAligned = false;
        continue;
      }
      const auto& window = *lane.capture->timing;
      if (window.count != result.callbacks || window.count == 0) {
        no(name + "window holds " + std::to_string(window.count) + " callbacks, not " +
           std::to_string(result.callbacks));
        result.windowsAligned = false;
        continue;
      }
      if (!lane.capture->singleRig) no(name + "changed rig during the window");
      bool aligned = window.count == result.entries.size();
      for (std::size_t j = 0; aligned && j < window.count; ++j)
        aligned = window.blocks[j].startNs == result.entries[j].steadyNs;
      if (!aligned) {
        no(name + "window is not the recorded callbacks");
        result.windowsAligned = false;
      }
      const auto& first = window.blocks[0];
      const auto& last = window.blocks[window.count - 1];
      bool flagged = false, counters = false, shape = false, rig = false;
      for (std::size_t j = 0; j < window.count; ++j) {
        const auto& row = window.blocks[j];
        flagged = flagged || row.discontinuity || row.before.protectedAudio || row.after.protectedAudio;
        counters = counters || row.after.gpuBlocks < row.before.gpuBlocks ||
                   row.after.fallbackBlocks < row.before.fallbackBlocks || row.after.dropouts < row.before.dropouts ||
                   row.after.protectedCpuBlocks < row.before.protectedCpuBlocks;
        shape = shape || row.frames != result.blockFrames;
        rig = rig || row.rigGeneration != first.rigGeneration;
      }
      if (flagged) no(name + "reported a discontinuity or protected audio");
      if (counters) no(name + "delivery counters went backwards");
      if (shape) no(name + "window has a callback of another size");
      if (rig) no(name + "window spans more than one rig");
      // Counters are cumulative. Any rise in any row, before or after, is a rise in the window.
      const auto rise = [&](auto member) {
        std::uint64_t highest = first.before.*member;
        for (std::size_t j = 0; j < window.count; ++j)
          highest = std::max({highest, window.blocks[j].before.*member, window.blocks[j].after.*member});
        return highest - first.before.*member;
      };
      if (const auto n = rise(&a2::CallbackWindow::Delivery::fallbackBlocks))
        no(name + "delivered " + std::to_string(n) + " fallback blocks");
      if (const auto n = rise(&a2::CallbackWindow::Delivery::protectedCpuBlocks))
        no(name + "delivered " + std::to_string(n) + " protected CPU blocks");
      if (const auto n = rise(&a2::CallbackWindow::Delivery::dropouts))
        no(name + "had " + std::to_string(n) + " dropouts");
      if (last.after.gpuBlocks <= first.before.gpuBlocks) no(name + "made no GPU progress");
    }
    result.complete = result.reasons.empty();
  }

  // Write per-lane input and output recordings (32-bit float stereo WAV), the raw
  // per-callback rows (JSONL, one file for the app's own entry observations and one per
  // lane for that lane's window, unfiltered and unaggregated) and one JSON evidence file.
  // Returns the path of the JSON file, or nothing. The JSON is raw app-side evidence. It is
  // not a live-a2-capture record and does not carry a host schedule: that is supplied
  // independently.
  static std::optional<std::filesystem::path> writeEvidence(const CaptureResult& result,
                                                             const std::filesystem::path& directory) {
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    if (error) return std::nullopt;
    const auto flag = [](bool value) { return value ? "true" : "false"; };

    std::ostringstream entry;
    for (std::size_t j = 0; j < result.entries.size(); ++j) {
      const auto& row = result.entries[j];
      entry << "{\"index\":" << j << ",\"observed_entry_steady_ns\":" << row.steadyNs
            << ",\"observed_entry_mach_ticks\":" << row.machTicks << ",\"frames\":" << row.frames
            << ",\"host_time_ns\":" << row.hostTimeNs << ",\"host_time_valid\":" << flag(row.hostTimeValid) << "}\n";
    }
    const auto entryPath = directory / "callback-entry.jsonl";
    if (!writeText(entryPath, entry.str())) return std::nullopt;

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
         << "  \"complete\": " << flag(result.complete) << ",\n"
         << "  \"recorder_valid\": " << flag(result.recorderValid) << ",\n"
         << "  \"windows_aligned\": " << flag(result.windowsAligned) << ",\n"
         << "  \"incomplete_reasons\": [";
    for (std::size_t i = 0; i < result.reasons.size(); ++i)
      json << (i ? ", " : "") << '"' << escape(result.reasons[i]) << '"';
    json << "],\n  \"clock\": {\n"
         << "    \"observed_entry\": \"observed_entry_steady_ns is std::chrono::steady_clock in nanoseconds read once "
            "at the start of the wrapper's process(); on macOS that is CLOCK_UPTIME_RAW. observed_entry_mach_ticks is "
            "mach_absolute_time read in the same callback (ticks; nanoseconds = ticks * numer / denom). These are "
            "observed entry times, not scheduled starts. The app has no schedule: the capture producer supplies "
            "it.\",\n"
         << "    \"mach_timebase_numer\": " << result.machNumer << ",\n"
         << "    \"mach_timebase_denom\": " << result.machDenom << ",\n"
         << "    \"lane_window_start_ns\": \"each lane's window start_ns is that same shared observed entry stamp; "
            "end_ns is the lane's own steady_clock reading at the end of its process()\",\n"
         << "    \"host_time\": \"host_time_ns and host_time_valid are ProcessContext values exactly as given. The "
            "Pulp 1.333.0 Standalone supplies none, so 0 and false are expected. They are never used for "
            "completeness.\"\n"
         << "  },\n"
         << "  \"callback_entry_file\": \"callback-entry.jsonl\",\n"
         << "  \"callback_entry_sha256\": \"" << fileSha256(entryPath) << "\",\n"
         << "  \"lanes\": [\n";
    for (std::size_t i = 0; i < result.lanes.size(); ++i) {
      const auto& lane = result.lanes[i];
      const auto stem = "lane-" + std::to_string(lane.index);
      const auto input = directory / (stem + "-input.wav");
      const auto output = directory / (stem + "-output.wav");
      const auto rows = directory / (stem + "-callbacks.jsonl");
      if (!writeWav(input, lane.input, result.sampleRate) || !writeWav(output, lane.output, result.sampleRate))
        return std::nullopt;
      std::ostringstream lines;
      if (lane.capture && lane.capture->timing) {
        const auto& window = *lane.capture->timing;
        const auto delivery = [&](const a2::CallbackWindow::Delivery& d) {
          std::ostringstream text;
          text << "{\"gpu_blocks\":" << d.gpuBlocks << ",\"fallback_blocks\":" << d.fallbackBlocks
               << ",\"dropouts\":" << d.dropouts << ",\"protected_cpu_blocks\":" << d.protectedCpuBlocks
               << ",\"live\":" << flag(d.live) << ",\"protected_audio\":" << flag(d.protectedAudio) << "}";
          return text.str();
        };
        for (std::size_t j = 0; j < window.count; ++j) {
          const auto& row = window.blocks[j];
          lines << "{\"index\":" << j << ",\"start_ns\":" << row.startNs << ",\"end_ns\":" << row.endNs
                << ",\"host_time_ns\":" << row.hostTimeNs << ",\"position\":" << row.position
                << ",\"rig_generation\":" << row.rigGeneration << ",\"sample_rate\":" << row.sampleRate
                << ",\"frames\":" << row.frames << ",\"realtime\":" << flag(row.realtime)
                << ",\"discontinuity\":" << flag(row.discontinuity) << ",\"before\":" << delivery(row.before)
                << ",\"after\":" << delivery(row.after) << "}\n";
        }
      }
      if (!writeText(rows, lines.str())) return std::nullopt;
      json << "    {\"index\": " << lane.index << ", \"processor_id\": " << lane.processorId
           << ", \"process_id\": " << result.processId
           << ", \"path_offset_frames\": " << Recorder::pathOffset(lane.index)
           << ", \"path_gain\": " << Recorder::pathGain(lane.index)
           << ", \"input_file\": \"" << input.filename().string() << "\""
           << ", \"input_sha256\": \"" << fileSha256(input) << "\""
           << ", \"output_file\": \"" << output.filename().string() << "\""
           << ", \"output_sha256\": \"" << fileSha256(output) << "\""
           << ", \"callbacks_file\": \"" << rows.filename().string() << "\""
           << ", \"callbacks_sha256\": \"" << fileSha256(rows) << "\"";
      if (lane.capture) {
        const auto& capture = *lane.capture;
        json << ", \"model_id\": \"" << capture.modelId << "\", \"model_sha256\": \"" << capture.modelSha256
             << "\", \"selected_child_index\": " << capture.child
             << ", \"added_latency_samples\": " << capture.addedLatency
             << ", \"reported_latency_samples\": " << capture.reportedLatency
             << ", \"single_rig\": " << flag(capture.singleRig);
        if (capture.timing) {
          const auto& window = *capture.timing;
          json << ", \"window_callbacks\": " << window.count << ", \"window_target\": " << window.target;
          if (window.count)
            json << ", \"initial_gpu_blocks\": " << window.blocks[0].before.gpuBlocks
                 << ", \"final_gpu_blocks\": " << window.blocks[window.count - 1].after.gpuBlocks;
        }
      }
      json << "}" << (i + 1 < result.lanes.size() ? "," : "") << "\n";
    }
    json << "  ]\n}\n";
    const auto path = directory / "lane-evidence.json";
    if (!writeText(path, json.str())) return std::nullopt;
    return path;
  }

  // ---- unattended qualification ---------------------------------------------
  // Explicit opt-in (--a2-lane-fixture). After prepare(), a worker owned by this object waits for
  // the device's callbacks, loads the fixture, arms one capture after a warmup, and writes the
  // evidence. It is joined by prepare(), release() and the destructor, so it cannot outlive the
  // lanes or race a reconfiguration.
  struct Qualification {
    std::filesystem::path fixture, evidence;
    std::string requiredSha256;  // Optional: refuse a fixture file whose bytes differ.
    double warmupSeconds = 10.0;
    bool audioOnly = false;  // Tests only: skip the lanes' GPU windows. Never complete.
  };
  void configureQualification(Qualification value) {
    stopWorker();
    qualification_ = std::move(value);
    qualified_ = !qualification_.fixture.empty();
  }
  // The worker's last word, for the log and for tests. Read it after release().
  std::string qualificationStatus() const {
    std::lock_guard lock(statusMutex_);
    return status_;
  }

private:
  enum class CaptureMode : std::uint8_t { idle, armed, running, finished };

  bool refuse(std::string reason) {
    std::lock_guard lock(statusMutex_);
    refusal_ = std::move(reason);
    return false;
  }
  void say(std::string text) {
    {
      std::lock_guard lock(statusMutex_);
      status_ = text;
    }
    std::cerr << "TONE3000 lane capture: " << text << '\n';
  }

  bool arm(std::uint64_t earliestNs, bool windows) {
    if (!lanesReady_.load(std::memory_order_acquire) || !recorder_.prepared() || !earliestNs ||
        captureMode_.load(std::memory_order_acquire) != CaptureMode::idle)
      return refuse("the capture is not prepared, or one is already armed");
    std::size_t armed = 0;
    for (; windows && armed < laneCount; ++armed)
      if (!lanes_[armed]->armA2Capture(earliestNs)) break;
    if ((windows && armed != laneCount) || !recorder_.startWriting()) {
      for (std::size_t i = 0; i < armed; ++i) (void)lanes_[i]->takeA2Capture(true);
      return refuse("all four lanes must be on the A2 GPU, with one model block each, to arm a capture");
    }
    std::fill(entries_.begin(), entries_.end(), EntryRow{});
    captureEarliestNs_.store(earliestNs, std::memory_order_relaxed);
    captureMode_.store(CaptureMode::armed, std::memory_order_release);
    return true;
  }

  static std::uint64_t nowNs() noexcept {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
  }
  static std::uint64_t machTicks() noexcept {
#if defined(__APPLE__)
    return mach_absolute_time();
#else
    return 0;
#endif
  }

  // Audio thread. Remember the callback size. A second, different size is recorded and never forgotten.
  void observe(std::uint32_t frames) noexcept {
    if (callbacksSeen_.load(std::memory_order_relaxed) < UINT32_MAX)
      callbacksSeen_.fetch_add(1, std::memory_order_relaxed);
    const auto seen = observedFrames_.load(std::memory_order_relaxed);
    if (!seen) observedFrames_.store(frames, std::memory_order_release);
    else if (seen != frames) framesVaried_.store(true, std::memory_order_release);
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

  static std::string escape(const std::string& text) {
    std::string result;
    for (const char c : text) {
      if (c == '"' || c == '\\') result += '\\';
      result += static_cast<unsigned char>(c) < 0x20 ? ' ' : c;
    }
    return result;
  }

  static bool writeText(const std::filesystem::path& path, const std::string& text) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    return static_cast<bool>(file);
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

  // Audio must be stopped (prepare, release, destruction).
  void stopCaptureServices() noexcept {
    const auto mode = captureMode_.load(std::memory_order_acquire);
    if (mode == CaptureMode::armed || mode == CaptureMode::running || mode == CaptureMode::finished) {
      captureMode_.store(CaptureMode::idle, std::memory_order_release);
      for (auto& processor : lanes_) (void)processor->takeA2Capture(true);
    }
    for (auto& processor : lanes_) processor->setCaptureEntryStamp(0);
    stampSet_ = false;
  }

  void startWorker() {
    stopWorker_.store(false, std::memory_order_release);
    worker_ = std::thread([this] { qualify(); });
  }
  void stopWorker() noexcept {
    stopWorker_.store(true, std::memory_order_release);
    if (worker_.joinable()) worker_.join();
  }
  // False when asked to stop.
  bool pause(double seconds) const {
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    while (!stopWorker_.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < end)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    return !stopWorker_.load(std::memory_order_acquire);
  }

  void qualify() {
    // A stable callback size must be seen before the recorder can be sized.
    while (callbacksSeen() < 32)
      if (!pause(0.05)) return;
    std::string sha;
    {
      std::ifstream file(qualification_.fixture, std::ios::binary);
      const std::vector<char> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
      if (bytes.empty()) return say("cannot read the fixture");
      sha = pulp::runtime::sha256_hex(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size());
    }
    if (!qualification_.requiredSha256.empty() && qualification_.requiredSha256 != sha)
      return say("the fixture SHA-256 is " + sha + ", not the one required");
    const auto audio = pulp::audio::read_audio_file(qualification_.fixture.string());
    if (!audio || audio->num_channels() != 2) return say("the fixture must be a readable stereo WAV");
    if (audio->sample_rate != static_cast<std::uint32_t>(sampleRate_))
      return say("the fixture is " + std::to_string(audio->sample_rate) + " Hz but the device runs at " +
                 std::to_string(sampleRate_) + " Hz. Convert it first");
    if (!setCaptureFixture(audio->channels[0], audio->channels[1], sha) || !prepareCapture())
      return say("refused: " + lastRefusal());
    if (!pause(qualification_.warmupSeconds)) return;
    const auto earliest = nowNs() + 250'000'000ull;
    if (!arm(earliest, !qualification_.audioOnly)) return say("refused: " + lastRefusal());
    say("recording all four lanes");
    while (!captureFinished())
      if (!pause(0.02)) return;
    const auto result = takeCapture();
    const auto path = result ? writeEvidence(*result, qualification_.evidence) : std::nullopt;
    if (!path) return say("could not write the evidence");
    say(std::string(result->complete ? "complete" : "INCOMPLETE") + ", evidence at " + path->string());
  }

  std::size_t heardLane_ = 0;
  std::array<std::unique_ptr<Lane>, laneCount> lanes_;
  std::array<std::unique_ptr<pulp::state::StateStore>, laneCount> stores_;
  std::array<std::uint32_t, laneCount> processorIds_{};
  StandaloneLanes lanes_host_;
  std::atomic<bool> lanesReady_{false};
  double sampleRate_ = 0;

  Recorder recorder_;
  std::vector<float> fixtureLeft_, fixtureRight_;
  std::string fixtureSha256_;
  std::vector<EntryRow> entries_;  // Sized by prepareCapture(); the audio thread writes it while running.
  std::atomic<CaptureMode> captureMode_{CaptureMode::idle};
  std::atomic<std::uint64_t> captureEarliestNs_{0};
  std::size_t captureCallback_ = 0;  // audio thread only while running
  bool stampSet_ = false;            // audio thread only
  std::atomic<std::uint32_t> observedFrames_{0}, callbacksSeen_{0};
  std::atomic<bool> framesVaried_{false};

  Qualification qualification_;
  bool qualified_ = false;
  std::thread worker_;
  std::atomic<bool> stopWorker_{false};
  mutable std::mutex statusMutex_;
  std::string status_, refusal_;
};

}  // namespace t3k
