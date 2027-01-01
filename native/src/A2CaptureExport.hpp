#pragma once

#include "A2CalibrationResources.hpp"
#include "A2TimingSelection.hpp"
#include "Processor.hpp"
#include <json.hpp>

#include <bit>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace t3k {

// Control worker only. A complete but unhealthy trace is still serialized,
// under a diagnostic filename. These counter checks match release intake.
[[nodiscard]] inline bool healthyA2CaptureForExport(const Processor::A2Capture& capture) noexcept {
  if (!capture.timing || capture.timing->count != capture.timing->target ||
      !capture.singleRig || capture.exportWindowFailed || capture.lifecycleDetached ||
      capture.deadlineDetached) return false;
  for (std::size_t i = 0; i < capture.timing->count; ++i) {
    const auto& row = capture.timing->blocks[i];
    if (row.rigGeneration != capture.rigGeneration || !row.realtime || row.discontinuity ||
        !row.before.live || !row.after.live || row.before.gpuBlocks == 0 ||
        row.after.gpuBlocks < row.before.gpuBlocks || row.before.protectedAudio ||
        row.after.protectedAudio || row.before.fallbackBlocks != 0 ||
        row.after.fallbackBlocks != 0 || row.before.dropouts != 0 ||
        row.after.dropouts != 0 || row.before.protectedCpuBlocks != 0 ||
        row.after.protectedCpuBlocks != 0) return false;
  }
  return true;
}

[[nodiscard]] inline const char* a2CaptureFilenameForExport(const Processor::A2Capture& capture) noexcept {
  if (!capture.timing || capture.timing->count != capture.timing->target) return "raw.partial.json";
  return healthyA2CaptureForExport(capture) ? "raw.json" : "raw.failed.json";
}

// Control thread only, after takeA2Capture(). The host owns both IDs and keeps
// the instance ID stable for this processor. Null means malformed controls.
// A short or failed trace is still raw evidence, with no schedule or verdict.
[[nodiscard]] inline bool validA2Capture(const Processor::A2Capture& capture,
                                         std::int64_t processId, std::int64_t instanceId,
                                         void (*checkpoint)(int, void*) = nullptr, void* context = nullptr) {
  if (processId <= 0 || instanceId <= 0 || !capture.timing || !capture.rigGeneration ||
      capture.worker > A2WorkerMode::sdk_fallback) return false;
  const auto& window = *capture.timing;
  if (!window.earliestNs || !a2::a2TimingRate(window.rate) || !a2::a2TimingBlock(window.frames) ||
      window.target != (window.rate == 44100 ? a2::CallbackWindow::capacity : 512) ||
      window.target > window.blocks.size() || window.count > window.target) return false;

  // Only the identifiers produced by a2TierId and the calibration loader may
  // carry text. In particular, never forward an arbitrary model or record path.
  const auto digest = [](std::string_view s) {
    return s.size() == 64 && s.find_first_not_of("0123456789abcdef") == s.npos;
  };
  const std::string_view model = capture.modelId;
  const bool lite = model.starts_with("tone3000-a2-lite-");
  const auto tier = lite ? "tone3000-a2-lite-" : "tone3000-a2-full-";
  const auto prefix = tier + std::to_string(capture.child) + "-";
  if (!digest(capture.modelSha256) || !model.starts_with(prefix) ||
      !digest(model.substr(prefix.size()))) return false;
  if (!capture.calibration.empty()) {
    const std::string_view id = capture.calibration;
    const auto first = id.find('-');
    if (first == id.npos) return false;
    const auto second = id.find('-', first + 1);
    if (second == id.npos) return false;
    const auto kind = lite ? A2CalibrationKind::Lite : A2CalibrationKind::Full;
    if (checkpoint) checkpoint(7, context); // allocating record identity validation
    if (id != a2_calibration_detail::recordId(id.substr(0, first),
                                             id.substr(first + 1, second - first - 1), kind))
      return false;
  }
  return true;
}

[[nodiscard]] inline nlohmann::json exportA2Capture(const Processor::A2Capture& capture,
                                                   std::int64_t processId, std::int64_t instanceId) {
  using Json = nlohmann::json;
  if (!validA2Capture(capture, processId, instanceId)) return nullptr;
  const auto& window = *capture.timing;

  Json raw = {
      {"schema", "tone3000.raw-a2-capture.v1"}, {"process_id", processId}, {"instance_id", instanceId},
      {"rig_generation", capture.rigGeneration}, {"single_rig", capture.singleRig},
      {"selected_child_index", capture.child}, {"model_id", capture.modelId},
      {"model_sha256", capture.modelSha256}, {"calibration_id", capture.calibration},
      {"worker_mode", a2WorkerModeName(capture.worker)}, {"added_latency_samples", capture.addedLatency},
      {"reported_pdc_samples", capture.reportedLatency}, {"earliest_ns", window.earliestNs},
      {"clock_domain", "cxx_steady_clock_ns"}, {"schedule_valid", false},
      {"sample_rate", window.rate}, {"block_size", window.frames}, {"target_count", window.target},
      {"callback_count", window.count}, {"callbacks", Json::array()}};
  const auto delivery = [](const a2::CallbackWindow::Delivery& d) -> Json {
    return {{"gpu_blocks", d.gpuBlocks}, {"fallback_blocks", d.fallbackBlocks}, {"dropouts", d.dropouts},
            {"protected_cpu_blocks", d.protectedCpuBlocks}, {"live", d.live}, {"protected_audio", d.protectedAudio}};
  };
  auto& callbacks = raw.at("callbacks");
  callbacks.get_ref<Json::array_t&>().reserve(window.count);
  for (std::size_t i = 0; i < window.count; ++i) {
    const auto& row = window.blocks[i];
    callbacks.push_back({
        {"monotonic_start_ns", row.startNs}, {"monotonic_end_ns", row.endNs},
        {"local_callback_index", i}, {"outer_cycle_ns", row.cycleNs},
        {"start_mach_ticks", row.startTicks}, {"end_mach_ticks", row.endTicks},
        {"host_time_ns", row.hostTimeNs}, {"host_time_valid", row.hostTimeValid},
        {"position_samples", row.position}, {"position_valid", row.positionValid},
        {"steady_sample", row.steadySample}, {"steady_sample_valid", row.steadySampleValid},
        {"timing_discontinuity", row.timingDiscontinuity},
        {"rig_generation", row.rigGeneration}, {"frames", row.frames},
        // JSON has no NaN or infinity. Retain the exact binary64 observation.
        {"sample_rate_bits", std::bit_cast<std::uint64_t>(row.sampleRate)},
        {"sample_rate", std::isfinite(row.sampleRate) ? Json(row.sampleRate) : Json(nullptr)},
        {"realtime", row.realtime}, {"discontinuity", row.discontinuity},
        {"before", delivery(row.before)}, {"after", delivery(row.after)}});
  }
  return raw;
}

// Control worker serialization. Unlike nlohmann::json, the objects here have
// nonallocating destruction, so a bad_alloc can unwind into the worker catch.
// Identifiers are validated, and copied text is JSON-escaped below.
[[nodiscard]] inline std::optional<std::string> exportA2CaptureText(
    const Processor::A2Capture& capture, std::int64_t processId, std::int64_t instanceId,
    void (*checkpoint)(int, void*) = nullptr, void* context = nullptr) {
  if (!validA2Capture(capture, processId, instanceId, checkpoint, context)) return std::nullopt;
  if (checkpoint) checkpoint(1, context); // identity validated, before text allocation
  const auto& window = *capture.timing;
  std::string out;
  out.reserve(512 + window.count * 720);
  const auto number = [&](auto value) {
    char digits[64];
    const auto [end, error] = std::to_chars(digits, digits + sizeof(digits), value);
    if (error != std::errc{}) throw std::runtime_error("A2 capture number encoding failed");
    out.append(digits, end);
  };
  const auto real = [&](double value) {
    char digits[64];
    const auto [end, error] = std::to_chars(
        digits, digits + sizeof(digits), value, std::chars_format::general,
        std::numeric_limits<double>::max_digits10);
    if (error != std::errc{}) throw std::runtime_error("A2 capture rate encoding failed");
    out.append(digits, end);
    // Preserve JSON's floating type for exact integral rates.
    if (std::string_view(digits, static_cast<std::size_t>(end - digits)).find_first_of(".eE") ==
        std::string_view::npos)
      out += ".0";
  };
  const auto boolean = [&](bool value) { out += value ? "true" : "false"; };
  const auto quoted = [&](std::string_view value) {
    constexpr char hex[] = "0123456789abcdef";
    out += '"';
    for (const unsigned char c : value) {
      if (c == '"' || c == '\\') { out += '\\'; out += static_cast<char>(c); }
      else if (c < 0x20) {
        out += "\\u00";
        out += hex[c >> 4];
        out += hex[c & 15];
      } else out += static_cast<char>(c);
    }
    out += '"';
  };
  const auto delivery = [&](const a2::CallbackWindow::Delivery& value) {
    out += "{\"gpu_blocks\":"; number(value.gpuBlocks);
    out += ",\"fallback_blocks\":"; number(value.fallbackBlocks);
    out += ",\"dropouts\":"; number(value.dropouts);
    out += ",\"protected_cpu_blocks\":"; number(value.protectedCpuBlocks);
    out += ",\"live\":"; boolean(value.live);
    out += ",\"protected_audio\":"; boolean(value.protectedAudio);
    out += '}';
  };
  out += "{\"schema\":\"tone3000.raw-a2-capture.v1\",\"process_id\":"; number(processId);
  out += ",\"instance_id\":"; number(instanceId);
  out += ",\"rig_generation\":"; number(capture.rigGeneration);
  out += ",\"single_rig\":"; boolean(capture.singleRig);
  out += ",\"selected_child_index\":"; number(capture.child);
  out += ",\"model_id\":"; quoted(capture.modelId);
  out += ",\"model_sha256\":"; quoted(capture.modelSha256);
  out += ",\"calibration_id\":"; quoted(capture.calibration);
  out += ",\"worker_mode\":"; quoted(a2WorkerModeName(capture.worker));
  out += ",\"added_latency_samples\":"; number(capture.addedLatency);
  out += ",\"reported_pdc_samples\":"; number(capture.reportedLatency);
  out += ",\"earliest_ns\":"; number(window.earliestNs);
  out += ",\"clock_domain\":\"cxx_steady_clock_ns\",\"schedule_valid\":false,\"sample_rate\":";
  number(window.rate);
  out += ",\"block_size\":"; number(window.frames);
  out += ",\"target_count\":"; number(window.target);
  out += ",\"callback_count\":"; number(window.count);
  out += ",\"callbacks\":[";
  for (std::size_t i = 0; i < window.count; ++i) {
    const auto& row = window.blocks[i];
    if (i) out += ',';
    out += "{\"monotonic_start_ns\":"; number(row.startNs);
    out += ",\"monotonic_end_ns\":"; number(row.endNs);
    out += ",\"local_callback_index\":"; number(i);
    out += ",\"outer_cycle_ns\":"; number(row.cycleNs);
    out += ",\"start_mach_ticks\":"; number(row.startTicks);
    out += ",\"end_mach_ticks\":"; number(row.endTicks);
    out += ",\"host_time_ns\":"; number(row.hostTimeNs);
    out += ",\"host_time_valid\":"; boolean(row.hostTimeValid);
    out += ",\"position_samples\":"; number(row.position);
    out += ",\"position_valid\":"; boolean(row.positionValid);
    out += ",\"steady_sample\":"; number(row.steadySample);
    out += ",\"steady_sample_valid\":"; boolean(row.steadySampleValid);
    out += ",\"timing_discontinuity\":"; boolean(row.timingDiscontinuity);
    out += ",\"rig_generation\":"; number(row.rigGeneration);
    out += ",\"frames\":"; number(row.frames);
    out += ",\"sample_rate_bits\":"; number(std::bit_cast<std::uint64_t>(row.sampleRate));
    out += ",\"sample_rate\":";
    if (std::isfinite(row.sampleRate)) real(row.sampleRate);
    else out += "null";
    out += ",\"realtime\":"; boolean(row.realtime);
    out += ",\"discontinuity\":"; boolean(row.discontinuity);
    out += ",\"before\":"; delivery(row.before);
    out += ",\"after\":"; delivery(row.after);
    out += '}';
    if (i == 0 && checkpoint) checkpoint(2, context); // nested row serialization
  }
  out += "]}\n";
  if (checkpoint) checkpoint(3, context); // fully built text unwinds on failure
  return out;
}

} // namespace t3k
