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
//   * Ordinary four-lane mode receives device input. Qualification mode
//     receives silence from its first callback until fixture recording starts,
//     and again after it ends, so device audio never enters CPU or GPU history.
//     During a capture every lane instead receives its
//     own deterministic path of an explicit fixture (see A2LaneAudio.hpp),
//     so that the four excitations are distinct.
//   * Lane outputs are kept separate and are never mixed. The device hears
//     exactly one lane, the "heard lane", which is also the lane the editor
//     is bound to. The other three lanes are processed and captured but are
//     silent at the device.
//   * Nothing here relaxes any verifier check and nothing is synthesized.

#include "A2CallbackTiming.hpp"
#include "A2CaptureExport.hpp"
#include "A2LaneAudio.hpp"
#include "FixtureLoad.hpp"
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
#include <functional>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <set>
#include <stdexcept>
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

namespace detail {
// ofstream::close flushes buffered bytes and records close/flush failures in
// the stream state. Keep this common to text, bare PCM and WAV evidence.
template <class File>
bool finishEvidenceFile(File& file) {
  file.close();
  return static_cast<bool>(file);
}
}  // namespace detail

// Embedded in the Standalone executable and printed by --a2-lanes-support.
// The release preflight looks for exactly this string in the installed
// module before it stops blocking the four-instance Standalone tier cells.
// The preflight wants the whole literal delimited by NUL bytes, found exactly once. The array itself starts with an
// explicit NUL, so the delimiter never depends on whatever the linker placed before it; its own terminator is the
// trailing one. quadLanesMarker points just past the leading NUL and is the same bytes, so there is one copy.
inline constexpr char quadLanesMarkerStorage[] = "\0tone3000.standalone-quad-lanes.v1";
inline constexpr const char* quadLanesMarker = quadLanesMarkerStorage + 1;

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

  // The shared entry stamp that means "record nothing". Every armed window starts at a real clock reading, far above it.
  static constexpr std::uint64_t stopStamp = a2::stopEntryStamp;

  QuadProcessor() : QuadProcessor(Options{}) {}
  explicit QuadProcessor(Options options)
      : launchHeardLane_(options.heardLane), heardLane_(options.heardLane < laneCount ? options.heardLane : 0) {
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
    // Cancel any window an earlier rollback left held first, then forget the mark (as release() and prepare() do).
    pendingRollback_ = retireWindows(pendingRollback_, [&](std::size_t i) { return retire(i); }, [] {}, 1);
    pendingRollback_ = 0;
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
    preparedOnce_ = true;
    stopWorker();
    stopCaptureServices();
    lanesReady_.store(false, std::memory_order_release);
    if (qualified_) {
      qualificationSilence_.resize(2, std::max(0, context.max_buffer_size));
      qualificationSilence_.view().clear();
    }
    // Device input is never used while qualifying, and Pulp's Standalone may configure zero or one input channel.
    // The lanes always see the stereo silence, so their context says stereo input.
    auto laneContext = context;
    if (qualified_) laneContext.input_channels = 2;
    for (auto& processor : lanes_) processor->prepare(laneContext);
    pendingRollback_ = 0;  // Every lane has just cancelled its window with audio stopped: nothing is held any more.
    Lane* pointers[laneCount];
    for (std::size_t i = 0; i < laneCount; ++i) pointers[i] = lanes_[i].get();
    lanesReady_.store(lanes_host_.prepare({pointers[0], pointers[1], pointers[2], pointers[3]}, laneContext),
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
    pendingRollback_ = 0;  // As in prepare(): the lanes cancelled their windows while audio was stopped.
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
    // Read the outer entry before any work in this wrapper; every lane shares it.
    const auto modeAtEntry = captureMode_.load(std::memory_order_acquire);
    const auto entryNs = (modeAtEntry == CaptureMode::armed || modeAtEntry == CaptureMode::running) ? nowNs() : 0;
    const auto entryMachTicks = entryNs ? machTicks() : 0;
    output.clear();
    observe(static_cast<std::uint32_t>(output.num_samples()));
    // A qualification run never uses the device input (silence replaces it below), so the device's input shape, which
    // Pulp's Standalone may make mono or even absent, cannot decide whether the callback is usable. Otherwise the
    // input must be the stereo block the lanes expect.
    const bool inputUsable = qualified_ || (input.num_channels() == 2 && input.num_samples() == output.num_samples() &&
                                            input.has_valid_channels());
    if (!lanesReady_.load(std::memory_order_acquire) || output.num_channels() != 2 || !inputUsable) {
      missCallback();
      return;
    }

    // This boundary is upstream of every lane and therefore every CPU history
    // and GPU submission. Keep device samples out even while warming up, armed,
    // finished, or after a failed fixture load. The fixture replaces silence below.
    auto source = input;
    if (qualified_) {
      if (output.num_samples() > qualificationSilence_.num_samples()) {
        missCallback();
        return;
      }
      source = std::as_const(qualificationSilence_).view().slice(0, output.num_samples());
    }
    StandaloneLanes::Inputs inputs{source, source, source, source};
    auto mode = modeAtEntry;
    // Inhibit individual windows until the shared arm is committed, and after
    // completion. Never give a wrapped lane zero (its independent clock fallback).
    std::uint64_t stamp = stopStamp;
    if (mode == CaptureMode::armed || mode == CaptureMode::running) {
      // One clock reading per callback, shared by every lane's own window, so
      // the windows and the recorder start at the same callback.
      stamp = entryNs;
      if (mode == CaptureMode::armed && stamp >= captureEarliestNs_.load(std::memory_order_relaxed)) {
        captureCallback_ = 0;
        captureMode_.store(CaptureMode::running, std::memory_order_release);
        mode = CaptureMode::running;
      }
    }
    for (auto& lane : lanes_) lane->setCaptureEntryStamp(stamp);
    const bool capturing = mode == CaptureMode::running;
    // The outer call is bracketed: its entry is the row below, its exit is written when this
    // function returns, after lane dispatch and the output copy.
    struct ExitStamp {
      QuadProcessor* owner;
      std::size_t index;
      bool on;
      bool finish = false;  // Publish `finished` only from here, after the last stores to this callback's row.
      ~ExitStamp() {
        if (on && index < owner->entries_.size()) {
          owner->entries_[index].exitSteadyNs = nowNs();
          owner->entries_[index].exitMachTicks = machTicks();
        }
        if (finish) owner->captureMode_.store(CaptureMode::finished, std::memory_order_release);
      }
    } exitStamp{this, captureCallback_, capturing};
    if (capturing) {
      if (captureCallback_ < entries_.size())
        entries_[captureCallback_] = {stamp, entryMachTicks, context.host_time_ns,
                                      static_cast<std::uint32_t>(output.num_samples()),
                                      context.has_transport(pulp::format::TransportField::HostTime)};
      if (!recorder_.inputViews(captureCallback_, inputs)) {
        missedCallbacks_.fetch_add(1, std::memory_order_relaxed);
        exitStamp.finish = true;
        return;
      }
    }

    if (!lanes_host_.process(inputs, context)) {
      if (capturing) {
        // A failed callback is recorded as such, never skipped or replaced, and it makes the capture incomplete.
        missedCallbacks_.fetch_add(1, std::memory_order_relaxed);
        StandaloneLanes::Inputs none{};
        (void)recorder_.write(captureCallback_, inputs, none);
        exitStamp.finish = true;  // A failed dispatch ends the capture: it is incomplete and is not recorded to capacity.
      }
      return;
    }
    StandaloneLanes::Inputs outputs{};
    for (std::size_t i = 0; i < laneCount; ++i) outputs[i] = lanes_host_.output(i);
    if (capturing) {
      (void)recorder_.write(captureCallback_, inputs, outputs);
      exitStamp.finish = advanceCapture();
    }
    const auto& heard = outputs[heardLane_];
    if (heard.num_channels() == 2 && heard.num_samples() == output.num_samples()) {
      for (std::size_t channel = 0; channel < 2; ++channel)
        std::copy_n(heard.channel_ptr(channel), heard.num_samples(), output.channel_ptr(channel));
      // What the device actually got in this window, published with `finished`.
      if (capturing) heardMask_.fetch_or(1u << heardLane_, std::memory_order_relaxed);
    }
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
    // A finished capture not yet taken still needs the fixture it was made with. A new fixture
    // also retires the prepared recorder, so the next capture must be prepared against it.
    if (captureActive() || captureFinished()) return false;
    recorder_.clear();
    entries_.clear();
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
    // A finished capture nobody has taken holds the only copy of its recording and its lane windows.
    if (captureFinished()) return refuse("a finished capture has not been taken yet");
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
    // Provenance is frozen here and only this copy is reported.
    frozenSha_ = fixtureSha256_;
    frozenFrames_ = fixtureLeft_.size();
    frozenPath_ = qualification_.fixture.string();
    return true;
  }

  // Arm all four processors' own callback windows and the audio recorder for
  // the same callback. Returns false, with nothing left armed, otherwise.
  bool armCapture(std::uint64_t earliestNs) { return arm(earliestNs, true); }

  // Audio only: the same recorder without the processors' callback windows
  // (which exist only for a lane on the A2 GPU). Its result is never complete,
  // because its windows are absent, so it cannot stand in for a GPU capture.
#if defined(T3K_TEST_QUAD_HOOKS)
  bool armAudioCapture(std::uint64_t earliestNs) { return arm(earliestNs, false); }
#endif

  // Audio thread's view of each lane's last block, until the next callback.
  pulp::audio::BufferView<const float> laneOutput(std::size_t index) const noexcept {
    return lanes_host_.output(index);
  }

  bool captureFinished() const noexcept {
    return captureMode_.load(std::memory_order_acquire) == CaptureMode::finished;
  }
  // True once the audio thread has crossed the arm time and is recording callbacks. Armed is not recording.
  bool captureRecording() const noexcept { return captureMode_.load(std::memory_order_acquire) == CaptureMode::running; }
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
    std::uint64_t exitSteadyNs = 0, exitMachTicks = 0;  // After lane dispatch and the output copy.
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
    std::string fixtureSha256;  // Empty when the caller did not supply it. Frozen at prepareCapture().
    std::size_t fixtureFrames = 0;
    std::string fixturePath;
    std::size_t callbacks = 0;
    std::uint32_t machNumer = 0, machDenom = 0;  // mach_timebase_info, 0 when not on macOS.
    bool framesVaried = false, recorderComplete = false;
    std::size_t heardLane = 0;          // The lane copied to the device. Constant for the window.
    std::size_t launchHeardLane = 0;    // The lane asked for at launch (--a2-heard-lane).
    std::uint32_t heardMask = 0;        // Bit n: lane n's output was copied to the device during the window.
    std::uint32_t missedCallbacks = 0;  // Callbacks that could not be processed while recording.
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
    result.recorderValid = status.valid;
    result.recorderComplete = status.complete;
    result.framesVaried = framesVaried_.load(std::memory_order_acquire);
    result.heardLane = heardLane_;
    result.launchHeardLane = launchHeardLane_;
    result.heardMask = heardMask_.load(std::memory_order_acquire);
    result.fixtureSha256 = frozenSha_;
    result.fixtureFrames = frozenFrames_;
    result.fixturePath = frozenPath_;
    result.missedCallbacks = missedCallbacks_.load(std::memory_order_acquire);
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
    for (auto& lane : lanes_) lane->setCaptureEntryStamp(stopStamp);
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
    if (result.heardLane != result.launchHeardLane || result.heardMask != (1u << result.heardLane))
      no("the lane copied to the device is not exactly the lane chosen at launch");
    if (result.missedCallbacks) no(std::to_string(result.missedCallbacks) + " callback(s) could not be processed while recording");
    for (std::size_t j = 0; j < result.entries.size(); ++j) {
      const auto& row = result.entries[j];
      if (!row.exitSteadyNs || row.exitSteadyNs < row.steadyNs || (row.machTicks && row.exitMachTicks < row.machTicks)) {
        no("the outer callback " + std::to_string(j) + " has no valid exit time");
        break;
      }
    }
#if defined(__APPLE__)
    if (!result.machNumer || !result.machDenom) no("no mach timebase was recorded");
#endif
    for (std::size_t j = 1; j < result.entries.size(); ++j) {
      // One outer callback is over before the next begins.
      const auto& a = result.entries[j - 1];
      const auto& b = result.entries[j];
      if ((a.exitSteadyNs && b.steadyNs < a.exitSteadyNs) || (a.exitMachTicks && b.machTicks < a.exitMachTicks)) {
        no("outer callback " + std::to_string(j) + " began before the previous one ended");
        break;
      }
    }
    if (!result.processId) no("the process id is missing");
    {
      bool bad = false;
      for (std::size_t a = 0; a < result.lanes.size(); ++a) {
        bad = bad || !result.lanes[a].processorId;
        for (std::size_t b = a + 1; b < result.lanes.size(); ++b)
          bad = bad || result.lanes[a].processorId == result.lanes[b].processorId;
      }
      if (bad) no("lane processor ids are not distinct and positive");
    }
    // Every model quantum is 128 frames at 48 kHz. The window must hold a whole number of them.
    std::uint64_t quanta = 0;
    {
      const std::uint64_t numerator = static_cast<std::uint64_t>(result.callbacks) * result.blockFrames * 48000u;
      const std::uint64_t denominator = static_cast<std::uint64_t>(result.sampleRate) * 128u;
      if (!denominator || numerator % denominator) no("the window is not a whole number of 128-frame model quanta");
      else quanta = numerator / denominator;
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
      if (result.entries.size() != window.count) {
        // Never index the entries by the window's rows unless the two agree.
        no(name + "window has " + std::to_string(window.count) + " rows but " + std::to_string(result.entries.size()) +
           " outer callbacks were observed");
        result.windowsAligned = false;
        continue;
      }
      if (!lane.capture->singleRig) no(name + "changed rig during the window");
      const auto& first = window.blocks[0];
      const auto& last = window.blocks[window.count - 1];
      // Every row, both of its delivery snapshots, and the step from each row to the next.
      bool cycle = false, timing = false, flagged = false, counters = false, gpuBackwards = false, shape = false,
           rig = false, realtime = false, live = false, rate = false, badPacing = false;
      const std::int64_t pacedNumerator = static_cast<std::int64_t>(result.blockFrames) * 48000;
      const std::int64_t pacedDenominator = std::max<std::int64_t>(1, static_cast<std::int64_t>(result.sampleRate) * 128);
      const std::int64_t minStep = pacedNumerator / pacedDenominator;
      const std::int64_t maxStep = minStep + (pacedNumerator % pacedDenominator != 0);
      std::int64_t phaseBegin = 0, phaseEnd = pacedDenominator;
      const auto& base = first.before;
      const auto steady = [&](const a2::CallbackWindow::Delivery& d) {
        return d.fallbackBlocks != base.fallbackBlocks || d.dropouts != base.dropouts ||
               d.protectedCpuBlocks != base.protectedCpuBlocks;
      };
      for (std::size_t j = 0; j < window.count; ++j) {
        const auto& row = window.blocks[j];
        const auto& entry = result.entries[j];
        // The shared entry stamp names the cycle. A lane's own start is its own, and is never earlier.
        cycle = cycle || row.cycleNs != entry.steadyNs;
        timing = timing || !row.startNs || row.startNs < row.cycleNs || row.endNs <= row.startNs ||
                 (entry.exitSteadyNs && row.endNs > entry.exitSteadyNs) ||
                 (entry.machTicks && (row.startTicks < entry.machTicks || row.endTicks < row.startTicks)) ||
                 (entry.exitMachTicks && row.endTicks > entry.exitMachTicks);
#if defined(__APPLE__)
        // On macOS every reading has a mach tick twin, and a missing one is a missing reading.
        timing = timing || !entry.machTicks || !entry.exitMachTicks || !row.startTicks || !row.endTicks;
#endif
        flagged = flagged || row.discontinuity || row.before.protectedAudio || row.after.protectedAudio;
        counters = counters || steady(row.before) || steady(row.after);
        // The audible delivery counter (NamStage.hpp 217-224 reads GpuNam.hpp 752-762 audibleDelivery, which is
        // delivery_gpu_) is advanced only inside the process path (Pulp 1.333.0 gpu_audio_transport.cpp 929-964,
        // via the calls at lines 581 and 739). The worker has its own counter. So the GPU delta belongs inside
        // a row, and any change between one row's after and the next row's before is a contradiction.
        gpuBackwards = gpuBackwards || row.after.gpuBlocks < row.before.gpuBlocks ||
                       (j && row.before.gpuBlocks != window.blocks[j - 1].after.gpuBlocks);
        // The producer's continuous-phase pacing rule (runtime produce_live_a2_capture.py validate_raw). This counter is
        // the SDK callback-side selected-output counter (GpuNam.hpp audibleDelivery, Pulp gpu_audio_transport.cpp),
        // which advances by the resampler's whole model quanta per callback: every step is floor or ceil of
        // block * 48000 / (rate * 128) and one phase must explain every cumulative prefix. The causal lead changes
        // which input produced an output, not how many quanta a callback selects: no latency allowance, no slack.
        if (row.after.gpuBlocks >= row.before.gpuBlocks) {
          const auto step = static_cast<std::int64_t>(row.after.gpuBlocks - row.before.gpuBlocks);
          badPacing = badPacing || step < minStep || step > maxStep ||
                      !a2::advanceContinuousPhase(phaseBegin, phaseEnd, pacedNumerator, pacedDenominator, step);
        }
        shape = shape || row.frames != result.blockFrames;
        rig = rig || row.rigGeneration != first.rigGeneration;
        realtime = realtime || !row.realtime;
        live = live || !row.before.live || !row.after.live;
        rate = rate || row.sampleRate != static_cast<double>(result.sampleRate);
      }
      if (cycle || result.entries.size() != window.count) {
        no(name + "window is not the recorded callbacks");
        result.windowsAligned = false;
      }
      if (timing) no(name + "has a callback without its own valid start and end inside the outer callback");
      if (flagged) no(name + "reported a discontinuity or protected audio");
      if (counters) no(name + "delivered a fallback or protected CPU block, or dropped out, at some callback");
      if (gpuBackwards) no(name + "GPU counter went backwards or changed between callbacks");
      if (badPacing) no(name + "GPU delivery violates per-callback pacing or one continuous resampler phase");
      if (shape) no(name + "window has a callback of another size");
      if (rig) no(name + "window spans more than one rig");
      if (realtime) no(name + "ran a callback that was not realtime");
      if (live) no(name + "was not live for every callback");
      if (rate) no(name + "saw a sample rate other than " + std::to_string(result.sampleRate));
      if (last.after.gpuBlocks < first.before.gpuBlocks ||
          last.after.gpuBlocks - first.before.gpuBlocks != quanta)
        no(name + "GPU blocks advanced by " +
           std::to_string(last.after.gpuBlocks >= first.before.gpuBlocks ? last.after.gpuBlocks - first.before.gpuBlocks : 0) +
           ", not exactly the window's " + std::to_string(quanta) + " quanta");
    }
    // The lanes run one after another inside a cycle, in lane order: each starts after the last one ended.
    if (result.lanes.size() == laneCount) {
      bool serial = true, usable = true;
      for (std::size_t k = 0; k < laneCount; ++k)
        usable = usable && result.lanes[k].index == k && result.lanes[k].capture && result.lanes[k].capture->timing &&
                 result.lanes[k].capture->timing->count == result.callbacks;
      for (std::size_t j = 0; usable && j < result.callbacks; ++j)
        for (std::size_t k = 1; k < laneCount; ++k) {
          const auto& before = result.lanes[k - 1].capture->timing->blocks[j];
          const auto& after = result.lanes[k].capture->timing->blocks[j];
          serial = serial && after.startNs >= before.endNs && after.startTicks >= before.endTicks;
        }
      if (!usable) no("lanes are not in order, or a lane window is missing, so lane order cannot be checked");
      else if (!serial) no("a lane started before the previous lane of its cycle ended");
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
    // Exclusive ownership prevents restarts (or concurrent captures) from
    // truncating earlier evidence or mixing windows after a partial write.
    if (!std::filesystem::create_directories(directory, error) || error) return std::nullopt;
    const auto flag = [](bool value) { return value ? "true" : "false"; };
    // One name for the window every file below belongs to: the process, the rate and the first and last cycle.
    const auto windowId = "w-" + std::to_string(result.processId) + "-" + std::to_string(result.sampleRate) + "-" +
                          std::to_string(result.entries.empty() ? 0 : result.entries.front().steadyNs) + "-" +
                          std::to_string(result.entries.empty() ? 0 : result.entries.back().steadyNs);

    std::ostringstream entry;
    for (std::size_t j = 0; j < result.entries.size(); ++j) {
      const auto& row = result.entries[j];
      entry << "{\"index\":" << j << ",\"observed_entry_steady_ns\":" << row.steadyNs
            << ",\"observed_entry_mach_ticks\":" << row.machTicks << ",\"outer_exit_steady_ns\":" << row.exitSteadyNs
            << ",\"outer_exit_mach_ticks\":" << row.exitMachTicks << ",\"cycle_ns\":" << row.steadyNs << ",\"heard_lane_index\":" << result.heardLane
            << ",\"schedule_valid\":false,\"frames\":" << row.frames
            << ",\"host_time_ns\":" << row.hostTimeNs << ",\"host_time_valid\":" << flag(row.hostTimeValid) << "}\n";
    }
    const auto entryPath = directory / "callback-entry.jsonl";
    if (!writeText(entryPath, entry.str())) return std::nullopt;

    if (result.heardLane >= result.lanes.size()) return std::nullopt;
    const auto heardBytes = f32leBytes(result.lanes[result.heardLane].output);
    const auto heardSha = pulp::runtime::sha256_hex(reinterpret_cast<const std::uint8_t*>(heardBytes.data()), heardBytes.size());
    std::ostringstream json;
    json << "{\n  \"schema\": \"tone3000.standalone-lane-evidence.v1\",\n"
         << "  \"marker\": \"" << quadLanesMarker << "\",\n"
         << "  \"process_id\": " << result.processId << ",\n"
         << "  \"sample_rate\": " << result.sampleRate << ",\n"
         << "  \"block_size\": " << result.blockFrames << ",\n"
         << "  \"fixture_sha256\": \"" << result.fixtureSha256 << "\",\n"
         << "  \"fixture_frames\": " << result.fixtureFrames << ",\n"
         << "  \"fixture_path\": \"" << escape(result.fixturePath) << "\",\n"
         << "  \"callback_count\": " << result.callbacks << ",\n"
         << "  \"window_id\": \"" << windowId << "\",\n"
         << "  \"heard_lane_index\": " << result.heardLane << ",\n"
         << "  \"launch_heard_lane_index\": " << result.launchHeardLane << ",\n"
         << "  \"observed_heard_lane_mask\": " << result.heardMask << ",\n"
         << "  \"heard_lane_fixed\": true,\n"
         << "  \"heard_output_f32le_file\": \"lane-" << result.heardLane << "-output.f32le\",\n"
         << "  \"heard_output_f32le_sha256\": \"" << heardSha << "\",\n"
         << "  \"first_outer_index\": 0,\n  \"last_outer_index\": " << (result.callbacks ? result.callbacks - 1 : 0) << ",\n"
         << "  \"first_cycle_ns\": " << (result.entries.empty() ? 0 : result.entries.front().steadyNs) << ",\n"
         << "  \"last_cycle_ns\": " << (result.entries.empty() ? 0 : result.entries.back().steadyNs) << ",\n"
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
         << "    \"lane_window_start_ns\": \"cycle_ns is the outer callback's observed entry stamp, shared by all four "
            "lanes of one cycle; it gates the windows and names the cycle. start_ns and end_ns are each lane's OWN "
            "steady_clock readings at the entry and exit of its process(), and since_cycle_entry_ns is start_ns - cycle_ns: time since the observed cycle entry, never a scheduled delay, and it must not be copied into any scheduled-delay field. "
            "start_mach_ticks and end_mach_ticks are the same instants in mach_absolute_time. Outer exit is read "
            "after lane dispatch and the output copy. schedule_valid is always false: no schedule is claimed.\",\n"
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
      const auto inputPcm = directory / (stem + "-input.f32le");
      const auto outputPcm = directory / (stem + "-output.f32le");
      if (!writeWav(input, lane.input, result.sampleRate) || !writeWav(output, lane.output, result.sampleRate) ||
          !writeF32le(inputPcm, lane.input) || !writeF32le(outputPcm, lane.output))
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
          lines << "{\"lane\":" << lane.index << ",\"outer_index\":" << j << ",\"cycle_ns\":" << row.cycleNs
                << ",\"start_ns\":" << row.startNs << ",\"end_ns\":" << row.endNs
                << ",\"since_cycle_entry_ns\":" << (row.startNs >= row.cycleNs ? row.startNs - row.cycleNs : 0)
                << ",\"start_mach_ticks\":" << row.startTicks << ",\"end_mach_ticks\":" << row.endTicks
                << ",\"start_mach_ns\":" << machNs(row.startTicks, result) << ",\"end_mach_ns\":" << machNs(row.endTicks, result)
                << ",\"host_time_ns\":" << row.hostTimeNs << ",\"host_time_valid\":" << flag(row.hostTimeValid)
                << ",\"position\":" << row.position << ",\"position_valid\":" << flag(row.positionValid)
                << ",\"schedule_valid\":false"
                << ",\"rig_generation\":" << row.rigGeneration << ",\"sample_rate\":" << row.sampleRate
                << ",\"frames\":" << row.frames << ",\"realtime\":" << flag(row.realtime)
                << ",\"discontinuity\":" << flag(row.discontinuity) << ",\"before\":" << delivery(row.before)
                << ",\"after\":" << delivery(row.after) << "}\n";
        }
      }
      if (!writeText(rows, lines.str())) return std::nullopt;
      // The quad control worker already owns all four detached windows. Keep
      // their native raw exports beside the separate app-side lane evidence.
      // An invalid or missing lane remains visible in the incomplete manifest.
      if (lane.capture && lane.capture->timing) {
        const auto raw = exportA2CaptureText(*lane.capture, result.processId, lane.processorId);
        if (!raw && result.complete) return std::nullopt;
        if (raw && !writeText(directory / (stem + "-raw-a2.json"), *raw)) return std::nullopt;
      } else if (result.complete) return std::nullopt;
      json << "    {\"index\": " << lane.index << ", \"processor_id\": " << lane.processorId
           << ", \"process_id\": " << result.processId
           << ", \"path_offset_frames\": " << Recorder::pathOffset(lane.index)
           << ", \"path_gain\": " << Recorder::pathGain(lane.index)
           << ", \"window_id\": \"" << windowId << "\""
           << ", \"first_outer_index\": 0, \"last_outer_index\": " << (result.callbacks ? result.callbacks - 1 : 0)
           << ", \"channels\": 2, \"frames\": " << lane.input.size() / 2
           << ", \"input_wav_file\": \"" << input.filename().string() << "\""
           << ", \"input_wav_sha256\": \"" << fileSha256(input) << "\""
           << ", \"input_f32le_file\": \"" << inputPcm.filename().string() << "\""
           << ", \"input_f32le_sha256\": \"" << fileSha256(inputPcm) << "\""
           << ", \"input_f32le_frames\": " << lane.input.size() / 2 << ", \"input_f32le_channels\": 2"
           << ", \"output_wav_file\": \"" << output.filename().string() << "\""
           << ", \"output_wav_sha256\": \"" << fileSha256(output) << "\""
           << ", \"output_f32le_file\": \"" << outputPcm.filename().string() << "\""
           << ", \"output_f32le_sha256\": \"" << fileSha256(outputPcm) << "\""
           << ", \"output_f32le_frames\": " << lane.output.size() / 2 << ", \"output_f32le_channels\": 2"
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
#if defined(T3K_TEST_QUAD_HOOKS)
    bool audioOnly = false;  // Tests only: skip the lanes' GPU windows. Never complete.
#endif
  };
  // Launch-time only: enabling qualification after ordinary processing would
  // retain device samples in model histories and the asynchronous GPU pipeline.
  void configureQualification(Qualification value) {
    if (preparedOnce_) throw std::logic_error("qualification must be configured before the first prepare");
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
    // All production window paths, including the public manual API, need the
    // same launch-time isolation. Audio-only test captures cannot be complete.
    if (windows && !qualified_)
      return refuse("A2 GPU capture requires launch-time qualification input isolation");
    if (!lanesReady_.load(std::memory_order_acquire) || !recorder_.prepared() || !earliestNs ||
        captureMode_.load(std::memory_order_acquire) != CaptureMode::idle)
      return refuse("the capture is not prepared, or one is already armed");
    // A lane that was still mid-write when an earlier arm was rolled back must be collected first.
    pendingRollback_ = retireWindows(pendingRollback_, [&](std::size_t i) { return retire(i); }, [] {}, 1);
    if (pendingRollback_)
      return refuse("a lane still holds a recording from an earlier arm: its window was busy and is not yet collected");
    std::size_t armed = 0;
    for (; windows && armed < laneCount; ++armed)
      if (!armLane(armed, earliestNs)) break;
    if ((windows && armed != laneCount) || !recorder_.startWriting()) {
      // The audio thread may be writing one of these windows right now. Wait for its writer to let go (control
      // thread only, never the audio thread); anything still held is collected before the next arm.
      std::uint32_t held = 0;
      for (std::size_t i = 0; i < armed; ++i) held |= 1u << i;
      pendingRollback_ = retireWindows(held, [&](std::size_t i) { return retire(i); },
                                       [] { std::this_thread::sleep_for(std::chrono::milliseconds(1)); }, 2000);
      if (pendingRollback_)
        return refuse("could not arm, and a lane's window is still busy; it will be collected before the next arm");
      return refuse("all four lanes must be on the A2 GPU, with one model block each, to arm a capture");
    }
    std::fill(entries_.begin(), entries_.end(), EntryRow{});
    missedCallbacks_.store(0, std::memory_order_relaxed);
    heardMask_.store(0, std::memory_order_relaxed);
    captureEarliestNs_.store(earliestNs, std::memory_order_relaxed);
    captureMode_.store(CaptureMode::armed, std::memory_order_release);
    return true;
  }

  bool retire(std::size_t lane) {
#if defined(T3K_TEST_QUAD_HOOKS)
    if (takeLaneHook) return takeLaneHook(lane);
#endif
    return static_cast<bool>(lanes_[lane]->takeA2Capture(true));
  }

  bool armLane(std::size_t lane, std::uint64_t earliestNs) {
#if defined(T3K_TEST_QUAD_HOOKS)
    if (armLaneHook) return armLaneHook(lane, earliestNs);
#endif
    return lanes_[lane]->armA2Capture(earliestNs);
  }
  std::uint32_t pendingRollback_ = 0;  // Control thread only: lanes whose window could not be collected yet.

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

public:
  // Collect every lane in mask with take(lane), trying up to `attempts` times with pause() between tries. Returns
  // the lanes still holding a recording. Control thread only. Public so a test can drive it with a busy lane.
  template <class Take, class Pause>
  static std::uint32_t retireWindows(std::uint32_t mask, Take&& take, Pause&& pause, int rounds) {
    // `rounds` bounds the whole call, not each lane: every round tries each lane still held, then pauses once.
    for (int round = 0; mask && round < rounds; ++round) {
      for (std::size_t lane = 0; lane < laneCount; ++lane)
        if ((mask & (1u << lane)) && take(lane)) mask &= ~(1u << lane);
      if (mask && round + 1 < rounds) pause();
    }
    return mask;
  }
  std::uint32_t pendingRollback() const noexcept { return pendingRollback_; }
#if defined(T3K_TEST_QUAD_HOOKS)
  // Tests only: replace a lane's arm and collect, to inject a partial-arm failure through the real arm().
  std::function<bool(std::size_t, std::uint64_t)> armLaneHook;
  std::function<bool(std::size_t)> takeLaneHook;
  void holdLaneForTest(std::uint32_t mask) noexcept { pendingRollback_ = mask; }
#endif

private:
  // Audio thread. A callback that cannot be processed while recording is a missing callback: count it
  // and stop, so the capture can never read as whole.
  void missCallback() noexcept {
    if (captureMode_.load(std::memory_order_acquire) != CaptureMode::running) return;
    missedCallbacks_.fetch_add(1, std::memory_order_relaxed);
    captureMode_.store(CaptureMode::finished, std::memory_order_release);
  }

  // True when that was the last callback. The caller publishes `finished` after its final stores.
  bool advanceCapture() noexcept { return ++captureCallback_ >= recorder_.status().capacityCallbacks; }

  static void copyPlanar(const pulp::audio::BufferView<const float>& view, std::vector<float>& destination) {
    destination.clear();
    if (view.num_channels() != 2 || !view.num_samples()) return;
    destination.reserve(view.num_samples() * 2);
    for (std::size_t channel = 0; channel < 2; ++channel)
      destination.insert(destination.end(), view.channel_ptr(channel), view.channel_ptr(channel) + view.num_samples());
  }

  // Ticks to nanoseconds with a wide intermediate. 0 when there is no timebase.
  static std::uint64_t machNs(std::uint64_t ticks, const CaptureResult& result) noexcept {
#if defined(__APPLE__)
    if (!result.machNumer || !result.machDenom) return 0;
    return static_cast<std::uint64_t>(static_cast<unsigned __int128>(ticks) * result.machNumer / result.machDenom);
#else
    (void)ticks;
    (void)result;
    return 0;
#endif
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
    return detail::finishEvidenceFile(file);
  }

  // The bare payload: interleaved little-endian float32, exactly the bytes of the WAV's data chunk.
  static std::string f32leBytes(const std::vector<float>& planar) {
    std::string bytes;
    if (planar.empty() || planar.size() % 2) return bytes;
    const auto frames = planar.size() / 2;
    bytes.reserve(planar.size() * sizeof(float));
    for (std::size_t frame = 0; frame < frames; ++frame)
      for (std::size_t channel = 0; channel < 2; ++channel) {
        const float value = planar[channel * frames + frame];
        std::uint32_t bits;
        std::memcpy(&bits, &value, sizeof bits);
        for (int shift = 0; shift < 32; shift += 8) bytes.push_back(static_cast<char>(bits >> shift));
      }
    return bytes;
  }
  static bool writeF32le(const std::filesystem::path& path, const std::vector<float>& planar) {
    const auto bytes = f32leBytes(planar);
    return !bytes.empty() && writeText(path, bytes);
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
    return detail::finishEvidenceFile(file);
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
    for (auto& processor : lanes_) processor->setCaptureEntryStamp(stopStamp);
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
    // One read, one buffer: the digest is of the bytes that were decoded.
    auto fixture = loadFixtureFile(qualification_.fixture, static_cast<std::uint32_t>(sampleRate_),
                                   qualification_.requiredSha256);
    if (!fixture.ok()) return say(fixture.error);
    if (!setCaptureFixture(std::move(fixture.left), std::move(fixture.right), fixture.sha256) || !prepareCapture())
      return say("refused: " + lastRefusal());
    if (!pause(qualification_.warmupSeconds)) return;
    const auto earliest = nowNs() + 250'000'000ull;
#if defined(T3K_TEST_QUAD_HOOKS)
    const bool windows = !qualification_.audioOnly;
#else
    const bool windows = true;
#endif
    if (!arm(earliest, windows)) return say("refused: " + lastRefusal());
    say("recording all four lanes");
    while (!captureFinished())
      if (!pause(0.02)) return;
    const auto result = takeCapture();
    const auto path = result ? writeEvidence(*result, qualification_.evidence) : std::nullopt;
    if (!path) return say("could not write the evidence");
    say(std::string(result->complete ? "complete" : "INCOMPLETE") + ", evidence at " + path->string());
  }

  // Fixed for the object's life: the lane copied to the device never changes during a window.
  const std::size_t launchHeardLane_ = 0;  // As given at launch (--a2-heard-lane), before any clamping.
  const std::size_t heardLane_ = 0;
  std::array<std::unique_ptr<Lane>, laneCount> lanes_;
  std::array<std::unique_ptr<pulp::state::StateStore>, laneCount> stores_;
  std::array<std::uint32_t, laneCount> processorIds_{};
  StandaloneLanes lanes_host_;
  pulp::audio::Buffer<float> qualificationSilence_;  // Sized and zeroed with audio stopped.
  bool preparedOnce_ = false;  // Control thread; qualification configuration is immutable after prepare.
  std::atomic<bool> lanesReady_{false};
  double sampleRate_ = 0;

  Recorder recorder_;
  std::vector<float> fixtureLeft_, fixtureRight_;
  std::string fixtureSha256_;
  std::string frozenSha_, frozenPath_;  // Copied at prepareCapture(); the only fixture provenance a result carries.
  std::size_t frozenFrames_ = 0;
  std::atomic<std::uint32_t> heardMask_{0};
  std::vector<EntryRow> entries_;  // Sized by prepareCapture(); the audio thread writes it while running.
  std::atomic<CaptureMode> captureMode_{CaptureMode::idle};
  std::atomic<std::uint64_t> captureEarliestNs_{0};
  std::size_t captureCallback_ = 0;  // audio thread only while running
  std::atomic<std::uint32_t> observedFrames_{0}, callbacksSeen_{0};
  std::atomic<bool> framesVaried_{false};
  std::atomic<std::uint32_t> missedCallbacks_{0};

  Qualification qualification_;
  bool qualified_ = false;
  std::thread worker_;
  std::atomic<bool> stopWorker_{false};
  mutable std::mutex statusMutex_;
  std::string status_, refusal_;
};

}  // namespace t3k
