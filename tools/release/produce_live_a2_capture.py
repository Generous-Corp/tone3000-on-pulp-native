#!/usr/bin/env python3
"""Private five-format A2 capture producer; requires an independently pinned host dispatch trace."""
from __future__ import annotations

import hashlib
import json
import math
from pathlib import Path
import re
import struct
import sys
from types import ModuleType

import live_a2_capture
import live_a2_evidence as private

FORMATS = {"Standalone": "coreaudio_planned_wake", "AU": "logic_engine",
           "VST3": "reaper_engine", "CLAP": "reaper_engine", "AAX": "pro_tools_engine"}
CELL_FIELDS = {"package_sha256", "plugin_bundle_sha256", "loaded_module_sha256", "host", "format",
               "sample_rate", "block_size", "instance_count", "a2_session_id", "fixture_sha256",
               "model_sha256", "a2_model_variant", "a2_model_id", "a2_calibration_record",
               "a2_calibration_record_sha256", "reported_pdc_samples", "rendered_output_sha256"}
LANE_FIELDS = {"index", "group_identity", "selected_child_index", "model_id", "excitation_sha256",
               "output_sha256", "gpu_status", "added_latency_samples", "deadline_met", "fallback_blocks"}
RAW_HEADER = {"schema", "process_id", "instance_id", "rig_generation", "single_rig",
              "selected_child_index", "model_id", "model_sha256", "calibration_id", "worker_mode",
              "added_latency_samples", "reported_pdc_samples", "earliest_ns", "clock_domain",
              "schedule_valid", "sample_rate", "block_size", "target_count", "callback_count", "callbacks"}
RAW_CALLBACK = {"monotonic_start_ns", "monotonic_end_ns", "local_callback_index", "outer_cycle_ns",
                "start_mach_ticks", "end_mach_ticks", "host_time_ns",
                "host_time_valid", "position_samples", "position_valid", "steady_sample",
                "steady_sample_valid", "timing_discontinuity", "rig_generation", "frames",
                "sample_rate_bits", "sample_rate", "realtime", "discontinuity", "before", "after"}
DELIVERY = {"gpu_blocks", "fallback_blocks", "dropouts", "protected_cpu_blocks", "live", "protected_audio"}
DIGEST = re.compile(r"[0-9a-f]{64}\Z")
MODEL_SHA = "0c09c293df07f6e0871b4215f6bfc788f57509bf08b0b5a5ed2bbac04fc70967"
INPUT_SHA = "dc83b0f90c0ee5032cd4147c20532296ec4e2d7a742dcf1ff57ce32134a52f80"
MODEL_IDS = {
    "A2Lite": "tone3000-a2-lite-0-c6b2af108df838d35ae5ef9702a6392844ae75668b917c211663fece0418d77f",
    "A2Full": "tone3000-a2-full-1-bfe83dd1e3054eedc1ac98c388735ddb379ce1ba70ce2359785d4b965aa73949",
}
INT64_MAX = (1 << 63) - 1
UINT64_MAX = (1 << 64) - 1
UINT32_MAX = (1 << 32) - 1
# The stamped bridge reserves sequence values from 2^63 onward. Its delivery
# count is uint64, but a qualifying active window cannot cross that boundary.
# GpuNam reads the SDK transport's callback-side selected-output counter.
# The five-block causal lead changes which input produced that output, not the
# number of model quanta selected in a host callback. Across a continuous
# single-rig window, one resampler phase must explain every counter prefix.


def require(ok: bool, message: str) -> None:
    if not ok:
        raise ValueError(message)


def sha(raw: bytes) -> str:
    return hashlib.sha256(raw).hexdigest()


def finite_f32(data: bytes) -> bool:
    return len(data) % 4 == 0 and all(math.isfinite(value[0]) for value in struct.iter_unpack("<f", data))


def no_duplicates(pairs: list[tuple[str, object]]) -> dict:
    result = {}
    for key, value in pairs:
        require(key not in result, "duplicate JSON key")
        result[key] = value
    return result


def read_pinned(path: Path, pin: str, role="evidence", limit=private.JSON_LIMIT) -> dict:
    require(DIGEST.fullmatch(pin) is not None, "invalid evidence pin")
    raw = private.bounded(path, limit, role)
    require(sha(raw) == pin, f"SHA-256 differs for {role}")
    value = json.loads(private.json_text(raw), object_pairs_hook=no_duplicates,
                       parse_constant=lambda value: require(False, "nonfinite JSON"))
    require(type(value) is dict, f"expected JSON object in {role}")
    return value


def exact(value: dict, names: set[str], label: str) -> None:
    require(type(value) is dict and set(value) == names, f"wrong {label} fields")


def same_typed(left: object, right: object) -> bool:
    if type(left) is not type(right):
        return False
    if type(left) is dict:
        return left.keys() == right.keys() and all(same_typed(left[key], right[key]) for key in left)
    if type(left) is list:
        return len(left) == len(right) and all(same_typed(a, b) for a, b in zip(left, right))
    return left == right


def number(value: object, label: str, minimum: int = 0, maximum: int | None = None) -> int:
    require(type(value) is int and value >= minimum and (maximum is None or value <= maximum),
            f"invalid {label}")
    return value


def timestamp(value: object, label: str, minimum: int = 0) -> int:
    require(type(value) is int and minimum <= value <= UINT64_MAX, f"invalid {label}")
    return value


def positive_digest(value: object, label: str) -> str:
    require(type(value) is str and DIGEST.fullmatch(value) is not None and value != "0" * 64,
            f"invalid {label} digest")
    return value


def validate_identity(observed: dict, receipt: dict, expected_source_sha: str) -> tuple[dict, list[dict]]:
    exact(observed, {"schema", "cell", "process_id", "module_path", "lanes"}, "observed cell")
    require(observed["schema"] == "tone3000.raw-live-cell.v1", "wrong observed-cell schema")
    cell = observed["cell"]
    exact(cell, CELL_FIELDS, "observed cell identity")
    for key in CELL_FIELDS:
        require(type(cell[key]) is type(receipt[key]) and cell[key] == receipt[key],
                f"observed cell differs from receipt: {key}")
    loaded = receipt["loaded_module_identity"]
    require(type(observed["process_id"]) is int and observed["process_id"] == loaded["process_id"] and
            observed["module_path"] == loaded["module_path"], "loaded module/process mismatch")
    fmt = cell["format"]
    require(fmt in FORMATS and cell["instance_count"] in (1, 4), "unsupported A2 cell format/width")
    variant = cell["a2_model_variant"]
    require(variant in MODEL_IDS and cell["a2_model_id"] == MODEL_IDS[variant] and
            cell["model_sha256"] == MODEL_SHA and cell["fixture_sha256"] == expected_source_sha and
            cell["a2_calibration_record"] ==
            f"Mac17,7-26C62-{'lite' if variant == 'A2Lite' else 'full'}.json",
            "A2 model/fixture/calibration identity mismatch")
    positive_digest(cell["a2_calibration_record_sha256"], "A2 calibration")
    lanes = observed["lanes"]
    require(type(lanes) is list and len(lanes) == cell["instance_count"], "observed lane count")
    for index, lane in enumerate(lanes):
        exact(lane, LANE_FIELDS, "observed lane")
        binding, evidence = receipt["a2_instance_bindings"][index], receipt["a2_lane_evidence"][index]
        for key in ("index", "group_identity", "selected_child_index", "model_id"):
            require(type(lane[key]) is type(binding[key]) and lane[key] == binding[key],
                    f"observed lane {index} binding mismatch")
        for key in ("excitation_sha256", "output_sha256", "gpu_status", "added_latency_samples",
                    "deadline_met", "fallback_blocks"):
            require(type(lane[key]) is type(evidence[key]) and lane[key] == evidence[key],
                    f"observed lane {index} evidence mismatch")
        require(lane["index"] == index and lane["deadline_met"] is True and lane["fallback_blocks"] == 0,
                "observed lane failed deadline or fallback")
        require(lane["selected_child_index"] == (0 if variant == "A2Lite" else 1) and
                lane["model_id"] == MODEL_IDS[variant], "lane child/tier mismatch")
        positive_digest(lane["excitation_sha256"], "excitation")
        positive_digest(lane["output_sha256"], "output")
    return cell, lanes


def validate_audio(audio: dict, lanes: list[dict], cell: dict, count: int) -> dict[Path, bytes]:
    exact(audio, {"schema", "encoding", "lanes", "mix_path", "mix_sha256"}, "audio map")
    require(audio["schema"] == "tone3000.raw-live-audio.v1" and
            audio["encoding"] in ("f32le-planar-stereo", "f32le-interleaved-stereo"),
            "wrong audio encoding/schema")
    require(type(audio["lanes"]) is list and len(audio["lanes"]) == len(lanes), "audio lane count")
    expected_bytes = count * cell["block_size"] * 2 * 4
    require(0 < expected_bytes <= private.PCM_LIMIT, "audio exceeds window limit")
    all_hashes = []
    buffers = {}
    for index, entry in enumerate(audio["lanes"]):
        exact(entry, {"index", "input_path", "input_sha256", "output_path", "output_sha256"}, "audio lane")
        require(number(entry["index"], "audio lane index") == index, "audio lane order")
        for role, target in (("input", "excitation_sha256"), ("output", "output_sha256")):
            path = Path(entry[f"{role}_path"])
            digest = positive_digest(entry[f"{role}_sha256"], "audio")
            data = private.bounded(path, expected_bytes, f"lane {index} {role} audio")
            require(len(data) == expected_bytes and finite_f32(data) and
                    sha(data) == digest == lanes[index][target],
                    f"audio {role} bytes/pin mismatch")
            buffers[path] = data
            all_hashes.append(digest)
    require(len(set(all_hashes)) == len(all_hashes), "lane input/output audio hashes alias")
    mix_path = Path(audio["mix_path"])
    mix_sha = positive_digest(audio["mix_sha256"], "mix audio")
    mix = buffers.get(mix_path)
    if mix is None:
        mix = private.bounded(mix_path, expected_bytes, "rendered mix")
    require(len(mix) == expected_bytes and finite_f32(mix) and
            sha(mix) == mix_sha == cell["rendered_output_sha256"],
            "rendered mix bytes/pin mismatch")
    buffers[mix_path] = mix
    return buffers


def validate_schedule(schedule: dict, source: dict, cell: dict, observed: dict, count: int) -> list[dict]:
    names = {"schema", "source_kind", "source_artifact_sha256", "clock_domain", "process_id",
             "module_path", "a2_session_id", "host", "format", "sample_rate", "block_size",
             "callback_count", "monotonic_epoch_ns", "cycles"}
    exact(schedule, names, "normalized host schedule")
    exact(source, names - {"source_artifact_sha256"} | {"source_capture_id"}, "host dispatch source")
    require(schedule["schema"] == "tone3000.host-schedule.v1" and
            source["schema"] == "tone3000.host-dispatch-trace.v1", "wrong schedule/source schema")
    require(schedule["source_kind"] == source["source_kind"] == FORMATS[cell["format"]],
            "wrong host dispatch source kind")
    require(type(source["source_capture_id"]) is str and bool(source["source_capture_id"]),
            "missing source capture ID")
    for key in names - {"schema", "source_artifact_sha256"}:
        require(same_typed(schedule[key], source[key]),
                f"normalized schedule differs from independently pinned source: {key}")
    require(schedule["clock_domain"] == "cxx_steady_clock_ns", "unmapped schedule clock domain")
    for key, value in (("process_id", observed["process_id"]), ("module_path", observed["module_path"]),
                       ("a2_session_id", cell["a2_session_id"]), ("host", cell["host"]),
                       ("format", cell["format"]), ("sample_rate", cell["sample_rate"]),
                       ("block_size", cell["block_size"]), ("callback_count", count)):
        require(type(schedule[key]) is type(value) and schedule[key] == value,
                f"host schedule {key} mismatch")
    epoch = timestamp(schedule["monotonic_epoch_ns"], "schedule epoch")
    cycles = schedule["cycles"]
    require(type(cycles) is list and len(cycles) == count and
            len({item["cycle_id"] for item in cycles}) == count, "missing/repeated host cycles")
    for index, cycle in enumerate(cycles):
        exact(cycle, {"index", "cycle_id", "planned_start_ns", "members"}, "host cycle")
        planned = epoch + index * cell["block_size"] * 1_000_000_000 // cell["sample_rate"]
        require(number(cycle["index"], "cycle index") == index and
                type(cycle["cycle_id"]) is str and bool(cycle["cycle_id"]) and
                timestamp(cycle["planned_start_ns"], "planned start") == planned,
                "host planned cycle sequence mismatch")
        require(type(cycle["members"]) is list and len(cycle["members"]) == cell["instance_count"],
                "host cycle lane membership mismatch")
    return cycles


def validate_raw(raws: list[dict], cell: dict, observed: dict, lanes: list[dict],
                 cycles: list[dict]) -> list[dict]:
    count, block, rate = len(cycles), cell["block_size"], cell["sample_rate"]
    paced_numerator, paced_denominator = block * 48000, rate * 128
    quanta, remainder = divmod(count * paced_numerator, paced_denominator)
    require(remainder == 0 and quanta >= 2, "window is not whole model quanta")
    min_step, step_remainder = divmod(paced_numerator, paced_denominator)
    max_step = min_step + (step_remainder != 0)
    require(len(raws) == len(lanes), "raw processor lane count")
    results = []
    # The four-lane recorder stores both IDs in uint32 fields. Other raw
    # exporters use the signed 64-bit arguments of validA2Capture.
    id_limit = UINT32_MAX if cell["format"] == "Standalone" and cell["instance_count"] == 4 else INT64_MAX
    instance_ids = []
    for index, (raw, lane) in enumerate(zip(raws, lanes, strict=True)):
        exact(raw, RAW_HEADER, "raw processor header")
        require(raw["schema"] == "tone3000.raw-a2-capture.v1" and
                raw["clock_domain"] == "cxx_steady_clock_ns" and raw["schedule_valid"] is False,
                "processor raw schema/clock/schedule claim")
        number(raw["instance_id"], "instance ID", 1, id_limit)
        number(raw["rig_generation"], "rig generation", 1, UINT64_MAX)
        require(number(raw["process_id"], "process ID", 1, id_limit) == observed["process_id"] and
                raw["single_rig"] is True and
                number(raw["selected_child_index"], "selected child") == lane["selected_child_index"] and
                raw["model_id"] == lane["model_id"] and raw["model_sha256"] == cell["model_sha256"] and
                raw["calibration_id"] == cell["a2_calibration_record"] and
                raw["worker_mode"] == "realtime", "raw processor model/rig/worker mismatch")
        instance_ids.append(raw["instance_id"])
        require(number(raw["added_latency_samples"], "added latency") == lane["added_latency_samples"] and
                number(raw["reported_pdc_samples"], "reported PDC") == cell["reported_pdc_samples"] and
                number(raw["sample_rate"], "sample rate", 1) == rate and
                number(raw["block_size"], "block size", 1) == block and
                number(raw["callback_count"], "callback count", 1) ==
                number(raw["target_count"], "target count", 1) == count == (588 if rate == 44100 else 512) and
                type(raw["callbacks"]) is list and len(raw["callbacks"]) == count,
                "raw processor window shape incomplete")
        require(timestamp(raw["earliest_ns"], "capture arm time", 1) <=
                timestamp(raw["callbacks"][0]["monotonic_start_ns"], "first callback entry", 1),
                "capture was armed after its first callback")
        before_first = None
        previous_after = None
        previous_steady = None
        phase_low, phase_high = 0, paced_denominator
        callbacks = []
        for i, row in enumerate(raw["callbacks"]):
            exact(row, RAW_CALLBACK, "raw callback")
            require(number(row["local_callback_index"], "local callback index") == i and
                    number(row["rig_generation"], "callback rig", 1) == raw["rig_generation"] and
                    number(row["frames"], "callback frames", 1) == block and
                    number(row["sample_rate_bits"], "sample rate bits") ==
                    struct.unpack("<Q", struct.pack("<d", float(rate)))[0] and
                    type(row["sample_rate"]) in (int, float) and row["sample_rate"] == rate and
                    row["realtime"] is True and row["discontinuity"] is False and
                    row["timing_discontinuity"] is False, "raw callback shape/discontinuity invalid")
            for flag in ("host_time_valid", "position_valid", "steady_sample_valid"):
                require(type(row[flag]) is bool, f"raw {flag} is not bool")
            for stamp in ("host_time_ns", "position_samples", "steady_sample"):
                number(row[stamp], f"raw {stamp}", -INT64_MAX - 1, INT64_MAX)
            steady = row["steady_sample"]
            require(0 <= steady <= INT64_MAX if row["steady_sample_valid"] else steady == 0,
                    "invalid raw steady sample")
            if row["steady_sample_valid"]:
                require(previous_steady is None or steady > previous_steady,
                        "raw steady sample did not advance")
                previous_steady = steady
            if not row["host_time_valid"]:
                require(row["host_time_ns"] == 0, "unavailable host time was synthesized")
            if cell["format"] in ("Standalone", "CLAP", "AAX"):
                require(row["host_time_valid"] is False and row["host_time_ns"] == 0,
                        "format cannot claim host time")
            start, end = timestamp(row["monotonic_start_ns"], "actual start", 1), timestamp(
                row["monotonic_end_ns"], "actual end", 1)
            require(end > start, "raw callback has no execution duration")
            outer = timestamp(row["outer_cycle_ns"], "outer observed entry")
            start_ticks = timestamp(row["start_mach_ticks"], "lane start mach ticks")
            end_ticks = timestamp(row["end_mach_ticks"], "lane end mach ticks")
            if cell["format"] == "Standalone" and cell["instance_count"] == 4:
                require(0 < outer <= start and 0 < start_ticks < end_ticks,
                        "quad callback lacks same-cycle lane clock observations")
            before, after = row["before"], row["after"]
            exact(before, DELIVERY, "before delivery")
            exact(after, DELIVERY, "after delivery")
            for delivery in (before, after):
                for field in ("gpu_blocks", "fallback_blocks", "dropouts", "protected_cpu_blocks"):
                    number(delivery[field], f"delivery {field}")
                require(delivery["live"] is True and delivery["protected_audio"] is False and
                        delivery["fallback_blocks"] == 0 and delivery["dropouts"] == 0 and
                        delivery["protected_cpu_blocks"] == 0, "fallback/protection in raw callback")
            require(after["gpu_blocks"] >= before["gpu_blocks"] and
                    (previous_after is None or before["gpu_blocks"] == previous_after),
                    "GPU counter changed outside captured callback window")
            if before_first is None:
                before_first = before["gpu_blocks"]
                require(before_first > 0, "initial live GPU counter has no prior selected delivery")
            require(before["gpu_blocks"] <= INT64_MAX and after["gpu_blocks"] <= INT64_MAX,
                    "GPU counter exceeds the SDK sequence space")
            previous_after = after["gpu_blocks"]
            delivered = after["gpu_blocks"] - before_first
            phase_low = max(phase_low, delivered * paced_denominator - (i + 1) * paced_numerator)
            phase_high = min(phase_high, (delivered + 1) * paced_denominator -
                             (i + 1) * paced_numerator)
            step = after["gpu_blocks"] - before["gpu_blocks"]
            require(min_step <= step <= max_step and phase_low < phase_high,
                    "GPU delivery violates per-callback pacing or one continuous resampler phase")
            cycle = cycles[i]
            member = cycle["members"][index]
            exact(member, {"lane_index", "instance_id", "local_callback_index",
                           "observed_start_ns", "observed_end_ns", "steady_sample"}, "host cycle member")
            member_steady = member["steady_sample"]
            require((type(member_steady) is int and 0 <= member_steady <= INT64_MAX and
                     member_steady == steady) if row["steady_sample_valid"] else member_steady is None,
                    "host cycle steady sample has wrong type or value")
            require(number(member["lane_index"], "schedule lane index") == index and
                    number(member["instance_id"], "schedule instance ID", 1) == raw["instance_id"] and
                    number(member["local_callback_index"], "schedule callback index") == i and
                    number(member["observed_start_ns"], "schedule observed start", 1) == start and
                    number(member["observed_end_ns"], "schedule observed end", 1) == end,
                    "host cycle does not join exact processor callback")
            scheduled = cycle["planned_start_ns"]
            delay = start - scheduled
            execution = end - start
            require(delay >= 0 and (delay + execution) * rate <= block * 1_000_000_000,
                    "host scheduled deadline missed")
            callbacks.append({"index": i, "frames": block, "scheduled_start_ns": scheduled,
                              "actual_start_ns": start, "start_delay_ns": delay,
                              "execution_ns": execution})
        require(previous_after - before_first == quanta and previous_after ==
                observed["lanes"][index].get("final_gpu_blocks", previous_after),
                "GPU delivery does not cover whole window")
        result = {key: lane[key] for key in LANE_FIELDS}
        result.update(initial_gpu_blocks=before_first, final_gpu_blocks=previous_after,
                      scheduled_deadline_misses=0, callback_overruns=0, protected_blocks=0,
                      callbacks=callbacks)
        if cell["format"] == "Standalone" and cell["instance_count"] == 4:
            result.update(process_id=raw["process_id"], processor_id=raw["instance_id"])
        results.append(result)
    require(len(set(instance_ids)) == len(instance_ids), "reused processor instance")
    return results


def quad_file(root: Path, name: object, digest: object,
              buffers: dict[Path, bytes], limit: int) -> tuple[Path, bytes]:
    require(type(name) is str and Path(name).name == name and name not in ("", ".", ".."),
            "quad evidence filename is not local")
    path = root / name
    data = buffers.get(path)
    if data is None:
        data = private.bounded(path, limit, "quad evidence")
        buffers[path] = data
    require(len(data) <= limit, "quad evidence exceeds size limit")
    require(sha(data) == positive_digest(digest, "quad file"), "quad evidence file/pin mismatch")
    return path, data


def quad_jsonl(root: Path, name: object, digest: object, count: int,
               buffers: dict[Path, bytes]) -> list[dict]:
    rows = []
    for line in quad_file(root, name, digest, buffers, private.QUAD_ROWS_LIMIT)[1].splitlines():
        row = json.loads(private.json_text(line), object_pairs_hook=no_duplicates,
                         parse_constant=lambda value: require(False, f"nonfinite JSON {value}"))
        require(type(row) is dict, "quad callback row is not an object")
        rows.append(row)
    require(len(rows) == count, "quad callback row count differs")
    return rows


FIXTURE_TOOL_SHA256 = "2fba053e585a09b1372484581db2d9c09455097ba8560fa2b51ce47cb5fdbad1"


def fixture_tool():
    # The caller may select evidence, never Python code or cached bytecode.
    path = Path(__file__).resolve().with_name("derive_live_fixture.py")
    source = private.bounded(path, private.CODE_LIMIT, "fixture helper")
    require(sha(source) == FIXTURE_TOOL_SHA256, "fixture helper SHA-256 mismatch")
    module = ModuleType("derive_live_fixture")
    module.__file__ = str(path)
    exec(compile(source, str(path), "exec", dont_inherit=True), module.__dict__)
    return module


def validate_fixture_chain(cell: dict, quad: dict, tools_dir: Path,
                           source_path: Path | None, record_path: Path | None,
                           record_sha: str | None, derived_dir: Path | None,
                           expected_source_sha: str) -> tuple[list[float], list[float]]:
    require(source_path is not None, "missing original fixture")
    source_bytes = private.bounded(source_path, private.SOURCE_LIMIT, "original fixture")
    require(sha(source_bytes) == expected_source_sha, "original fixture bytes differ from independent pin")
    derive = fixture_tool()
    rate = cell["sample_rate"]
    if rate == 48000:
        require(record_path is None and record_sha is None and derived_dir is None,
                "48 kHz uses the original fixture directly")
        _, _, samples = derive.read_wav(source_bytes)
        loaded_sha = expected_source_sha
        frames = len(samples[0])
        channels = tuple([[struct.unpack("<f", struct.pack("<f", value))[0] for value in channel]
                          for channel in samples])
    else:
        require(rate in (44100, 96000) and record_path is not None and
                derived_dir is not None and record_sha is not None, "missing fixture derivation record")
        record_bytes = private.bounded(record_path, private.REPLAY_LIMIT, "fixture derivation")
        require(sha(record_bytes) == record_sha, "fixture derivation SHA-256 mismatch")
        payloads = {source_path: source_bytes, record_path: record_bytes}
        for target in derive.TARGETS:
            path = derived_dir / f"fixture-{target}.wav"
            payloads[path] = private.bounded(path, private.DERIVED_LIMIT, "derived fixture")
        record = derive.verify(record_path, derived_dir, source_path, rebuild=True,
                               expected_sha256=expected_source_sha, read_bytes=payloads.__getitem__)
        selected = next(row for row in record["derived"] if row["sample_rate"] == rate)
        loaded = payloads[derived_dir / selected["file"]]
        loaded_sha, frames = selected["sha256"], selected["frames"]
        require(sha(loaded) == loaded_sha and len(loaded) == 44 + frames * 8,
                "loaded fixture changed after derivation replay")
        values = struct.iter_unpack("<ff", loaded[44:])
        left, right = [], []
        for a, b in values:
            left.append(a)
            right.append(b)
        channels = left, right
    require(type(quad.get("fixture_frames")) is int and quad["fixture_frames"] == frames and
            cell["fixture_sha256"] == expected_source_sha and
            quad.get("fixture_sha256") == loaded_sha and
            frames >= quad["callback_count"] * cell["block_size"] + 3,
            "loaded fixture digest/frames cannot supply this window")
    return channels


def validate_quad(quad: dict | None, root: Path | None, raws: list[dict], audio: dict,
                  cell: dict, observed: dict, cycles: list[dict], buffers: dict[Path, bytes],
                  tools_dir: Path, fixture_source: Path | None, fixture_record: Path | None,
                  fixture_record_sha: str | None, fixture_derived_dir: Path | None,
                  expected_source_sha: str) -> None:
    required = cell["format"] == "Standalone" and cell["instance_count"] == 4
    if not required:
        require(quad is None and root is None, "quad evidence belongs only to four-lane Standalone")
        return
    require(type(quad) is dict and root is not None and root.is_dir(), "missing pinned quad window export")
    fixture_left, fixture_right = validate_fixture_chain(cell, quad, tools_dir, fixture_source,
                                                          fixture_record, fixture_record_sha,
                                                          fixture_derived_dir, expected_source_sha)
    count, block, rate = raws[0]["callback_count"], cell["block_size"], cell["sample_rate"]
    for field, expected in (("schema", "tone3000.standalone-lane-evidence.v1"),
                            ("process_id", observed["process_id"]), ("sample_rate", rate),
                            ("block_size", block),
                            ("callback_count", count), ("frames", count * block),
                            ("first_outer_index", 0), ("last_outer_index", count - 1)):
        require(type(quad.get(field)) is type(expected) and quad[field] == expected,
                f"quad window {field} mismatch")
    require(quad.get("complete") is True and quad.get("recorder_valid") is True and
            quad.get("windows_aligned") is True and quad.get("incomplete_reasons") == [],
            "quad exporter did not complete one valid window")
    first = timestamp(quad.get("first_cycle_ns"), "first quad cycle", 1)
    last = timestamp(quad.get("last_cycle_ns"), "last quad cycle", first)
    window_id = f"w-{observed['process_id']}-{rate}-{first}-{last}"
    require(quad.get("window_id") == window_id, "quad window ID mismatch")
    clock = quad.get("clock")
    require(type(clock) is dict, "quad clock description missing")
    numer = number(clock.get("mach_timebase_numer"), "mach timebase numerator", 1)
    denom = number(clock.get("mach_timebase_denom"), "mach timebase denominator", 1)
    require(numer <= UINT32_MAX and denom <= UINT32_MAX, "invalid Mach timebase components")
    require(quad.get("callback_entry_file") == "callback-entry.jsonl",
            "quad callback entry filename is not canonical")
    entries = quad_jsonl(root, quad.get("callback_entry_file"),
                         quad.get("callback_entry_sha256"), count, buffers)
    require(timestamp(entries[0].get("observed_entry_steady_ns"), "first outer entry", 1) == first and
            timestamp(entries[-1].get("observed_entry_steady_ns"), "last outer entry", 1) == last,
            "quad outer endpoints differ from window ID")
    require(type(quad.get("lanes")) is list and len(quad["lanes"]) == 4 and
            all(type(lane) is dict for lane in quad["lanes"]) and
            audio["encoding"] == "f32le-interleaved-stereo", "quad lane/audio format mismatch")
    heard = number(quad.get("heard_lane_index"), "quad heard lane")
    require(heard == 0 and number(quad.get("launch_heard_lane_index"), "quad launch heard lane") == 0,
            "qualifying Standalone requires the preflight lane-zero device route")
    require(number(quad.get("observed_heard_lane_mask"), "observed heard lane mask") == 1,
            "quad device copy did not stay on lane zero")
    require(quad.get("heard_lane_fixed") is True, "quad heard lane was not fixed at launch")
    heard_file = quad["lanes"][heard].get("output_f32le_file") if heard < 4 else None
    require(heard < 4 and
            type(heard_file) is str and
            quad.get("heard_output_f32le_sha256") ==
            quad["lanes"][heard].get("output_f32le_sha256") == audio["mix_sha256"] and
            quad.get("heard_output_f32le_file") == heard_file and
            Path(audio["mix_path"]) == root / heard_file,
            "quad heard lane is not the rendered output")
    for i, entry in enumerate(entries):
        outer = timestamp(entry.get("observed_entry_steady_ns"), "outer entry", 1)
        exit_ns = timestamp(entry.get("outer_exit_steady_ns"), "outer exit", outer + 1)
        planned = timestamp(cycles[i]["planned_start_ns"], "planned outer start", 1)
        require(number(entry.get("index"), "outer index") == i and
                number(entry.get("heard_lane_index"), "outer heard lane") == 0 and
                number(entry.get("cycle_ns"), "outer cycle", 1) == outer and
                number(entry.get("frames"), "outer frames", 1) == block and
                entry.get("schedule_valid") is False and
                entry.get("host_time_valid") is False and
                number(entry.get("host_time_ns"), "outer raw host time") == 0,
                "quad outer row identity/clock mismatch")
        entry_ticks = timestamp(entry.get("observed_entry_mach_ticks"), "outer mach entry", 1)
        exit_ticks = timestamp(entry.get("outer_exit_mach_ticks"), "outer mach exit", entry_ticks + 1)
        # Positive ratio and interval containment bound all earlier converted ticks too.
        require(exit_ticks * numer // denom <= UINT64_MAX, "Mach timebase conversion exceeds uint64")
        require(i == 0 or entry_ticks >= entries[i - 1]["outer_exit_mach_ticks"],
                "quad outer Mach intervals overlap")
        require(outer >= planned and (exit_ns - planned) * rate <= block * 1_000_000_000 and
                (i == 0 or outer >= entries[i - 1]["outer_exit_steady_ns"]),
                "quad outer callback missed budget or overlapped another cycle")
    for index, (lane, raw) in enumerate(zip(quad["lanes"], raws, strict=True)):
        require(type(lane) is dict, "quad lane is not an object")
        require(timestamp(raw["earliest_ns"], "quad arm time", 1) <= first,
                "quad capture was armed after the shared outer gate")
        for field, expected in (("index", index), ("process_id", observed["process_id"]),
                                ("processor_id", raw["instance_id"]), ("window_id", window_id),
                                ("first_outer_index", 0), ("last_outer_index", count - 1),
                                ("channels", 2), ("frames", count * block),
                                ("window_callbacks", count), ("window_target", count),
                                ("selected_child_index", raw["selected_child_index"]),
                                ("model_id", raw["model_id"]), ("model_sha256", raw["model_sha256"]),
                                ("added_latency_samples", raw["added_latency_samples"]),
                                ("reported_latency_samples", raw["reported_pdc_samples"]),
                                ("single_rig", True),
                                ("initial_gpu_blocks", raw["callbacks"][0]["before"]["gpu_blocks"]),
                                ("final_gpu_blocks", raw["callbacks"][-1]["after"]["gpu_blocks"])):
            require(type(lane.get(field)) is type(expected) and lane[field] == expected,
                    f"quad lane {index} {field} mismatch")
        offset, gain = ((0, 1.0), (1, -0.75), (2, 0.5), (3, -0.25))[index]
        require(number(lane.get("path_offset_frames"), "quad excitation offset") == offset and
                type(lane.get("path_gain")) in (int, float) and
                math.isfinite(lane["path_gain"]) and lane["path_gain"] == gain,
                "quad lane excitation route differs from fixture path")
        require(lane.get("callbacks_file") == f"lane-{index}-callbacks.jsonl",
                "quad lane callback filename is not canonical")
        for role in ("input", "output"):
            for kind in ("wav", "f32le"):
                require(lane.get(f"{role}_{kind}_file") == f"lane-{index}-{role}.{kind}",
                        "quad lane audio filename is not canonical")
            pcm, payload = quad_file(root, lane.get(f"{role}_f32le_file"),
                                     lane.get(f"{role}_f32le_sha256"), buffers, count * block * 8)
            wav, wave = quad_file(root, lane.get(f"{role}_wav_file"),
                                  lane.get(f"{role}_wav_sha256"), buffers, count * block * 8 + 44)
            require(number(lane.get(f"{role}_f32le_frames"), "quad PCM frames") == count * block and
                    number(lane.get(f"{role}_f32le_channels"), "quad PCM channels") == 2 and
                    pcm == Path(audio["lanes"][index][f"{role}_path"]) and
                    lane[f"{role}_f32le_sha256"] == audio["lanes"][index][f"{role}_sha256"],
                    "quad PCM does not link to capture audio map")
            require(len(wave) >= 44 and len(payload) == count * block * 8,
                    "quad WAV or PCM length differs from window")
            header = struct.pack("<4sI4s4sIHHIIHH4sI", b"RIFF", len(wave) - 8,
                                 b"WAVE", b"fmt ", 16, 3, 2, rate, rate * 8, 8, 32,
                                 b"data", len(payload))
            require(len(wave) == 44 + len(payload) and wave[:44] == header and wave[44:] == payload,
                    "quad WAV and bare f32le payload differ")
            if role == "input":
                expected_input = bytearray()
                for frame in range(count * block):
                    expected_input.extend(struct.pack("<ff", fixture_left[frame + offset] * gain,
                                                      fixture_right[frame + offset] * gain))
                require(payload == expected_input, "quad excitation differs from loaded fixture replay")
        lines = quad_jsonl(root, lane.get("callbacks_file"), lane.get("callbacks_sha256"), count, buffers)
        for j, (line, row, entry) in enumerate(zip(lines, raw["callbacks"], entries, strict=True)):
            outer = entry["observed_entry_steady_ns"]
            require(number(line.get("lane"), "quad row lane") == index and
                    number(line.get("outer_index"), "quad row outer index") == j and
                    number(line.get("cycle_ns"), "quad row cycle", 1) == row["outer_cycle_ns"] == outer and
                    number(line.get("start_ns"), "quad lane start", 1) == row["monotonic_start_ns"] and
                    number(line.get("end_ns"), "quad lane end", 1) == row["monotonic_end_ns"] and
                    timestamp(line.get("start_mach_ticks"), "quad lane mach start", 1) == row["start_mach_ticks"] and
                    timestamp(line.get("end_mach_ticks"), "quad lane mach end", 1) == row["end_mach_ticks"] and
                    number(line.get("since_cycle_entry_ns"), "quad lane offset") ==
                    row["monotonic_start_ns"] - outer and
                    number(line.get("rig_generation"), "quad rig", 1) == raw["rig_generation"] and
                    line.get("host_time_valid") is False and
                    number(line.get("host_time_ns"), "quad raw host time") == row["host_time_ns"] == 0 and
                    type(line.get("position")) is int and line["position"] == row["position_samples"] and
                    line.get("position_valid") is row["position_valid"] and
                    line.get("schedule_valid") is False and line.get("realtime") is True and
                    line.get("discontinuity") is False and
                    same_typed(line.get("before"), row["before"]) and
                    same_typed(line.get("after"), row["after"]) and
                    number(line.get("frames"), "quad lane frames", 1) == block and
                    type(line.get("sample_rate")) is int and line["sample_rate"] == rate and
                    entry["outer_exit_steady_ns"] >= row["monotonic_end_ns"] and
                    entry["observed_entry_mach_ticks"] <= row["start_mach_ticks"] and
                    entry["outer_exit_mach_ticks"] >= row["end_mach_ticks"],
                    "quad lane callback does not match the same outer window")
            require(timestamp(line.get("start_mach_ns"), "quad converted Mach start") ==
                    row["start_mach_ticks"] * numer // denom and
                    timestamp(line.get("end_mach_ns"), "quad converted Mach end") ==
                    row["end_mach_ticks"] * numer // denom,
                    "quad mach timebase conversion mismatch")
            if index:
                previous = raws[index - 1]["callbacks"][j]
                require(row["monotonic_start_ns"] >= previous["monotonic_end_ns"],
                        "quad lanes overlapped inside one outer callback")
                require(row["start_mach_ticks"] >= previous["end_mach_ticks"],
                        "quad lane Mach intervals overlap")


def produce(receipt: dict, observed: dict, raws: list[dict], schedule: dict,
            source: dict, audio: dict, source_sha: str, tools_dir: Path,
            quad: dict | None = None, quad_root: Path | None = None,
            fixture_source: Path | None = None, fixture_record: Path | None = None,
            fixture_record_sha: str | None = None, fixture_derived_dir: Path | None = None,
            expected_source_sha: str | None = None) -> bytes:
    if expected_source_sha is None:
        expected_source_sha = INPUT_SHA
    cell, lanes = validate_identity(observed, receipt, expected_source_sha)
    require(schedule.get("source_artifact_sha256") == source_sha, "schedule source digest mismatch")
    count = number(schedule.get("callback_count"), "callback count", 1)
    buffers = validate_audio(audio, lanes, cell, count)
    cycles = validate_schedule(schedule, source, cell, observed, count)
    lane_rows = validate_raw(raws, cell, observed, lanes, cycles)
    validate_quad(quad, quad_root, raws, audio, cell, observed, cycles, buffers,
                  tools_dir, fixture_source, fixture_record, fixture_record_sha,
                  fixture_derived_dir, expected_source_sha)
    capture = dict(cell)
    capture.update(schema="tone3000.live-a2-capture.v1", process_id=observed["process_id"],
                   module_path=observed["module_path"], callback_count=count,
                   frames=count * cell["block_size"], monotonic_epoch_ns=schedule["monotonic_epoch_ns"],
                   lanes=lane_rows)
    quad_cell = cell["format"] == "Standalone" and cell["instance_count"] == 4
    live_a2_capture.verify(capture, receipt, require_processor_ids=quad_cell)
    return (json.dumps(capture, sort_keys=True, separators=(",", ":")) + "\n").encode()


def main() -> int:
    parser = private.EvidenceParser(prog="produce_live_a2_capture.py", description=__doc__)
    for name in ("receipt", "observed_cell", "schedule", "source_trace", "audio_map", "tools_dir", "out"):
        parser.add_argument("--" + name.replace("_", "-"), type=Path, required=True)
    for name in ("receipt_sha256", "observed_cell_sha256", "schedule_sha256", "source_trace_sha256",
                 "audio_map_sha256"):
        parser.add_argument("--" + name.replace("_", "-"), required=True)
    parser.add_argument("--raw-lane", type=Path, action="append", required=True)
    parser.add_argument("--raw-lane-sha256", action="append", required=True)
    parser.add_argument("--quad-evidence", type=Path)
    parser.add_argument("--quad-evidence-sha256")
    parser.add_argument("--fixture-source", type=Path)
    parser.add_argument("--fixture-source-sha256")
    parser.add_argument("--fixture-derivation-record", type=Path)
    parser.add_argument("--fixture-derivation-record-sha256")
    parser.add_argument("--fixture-derived-dir", type=Path)
    args = parser.parse_args()
    require(not args.out.exists() and args.tools_dir.is_dir(), "output must be new and release tools present")
    require(len(args.raw_lane) == len(args.raw_lane_sha256) and len(args.raw_lane) in (1, 4),
            "raw lane path/pin count")
    receipt = read_pinned(args.receipt, args.receipt_sha256)
    observed = read_pinned(args.observed_cell, args.observed_cell_sha256)
    schedule = read_pinned(args.schedule, args.schedule_sha256)
    source = read_pinned(args.source_trace, args.source_trace_sha256)
    audio = read_pinned(args.audio_map, args.audio_map_sha256)
    raws = [read_pinned(path, pin, "raw processor lane", private.RAW_LIMIT)
            for path, pin in zip(args.raw_lane, args.raw_lane_sha256, strict=True)]
    require((args.quad_evidence is None) == (args.quad_evidence_sha256 is None),
            "quad evidence path/pin pair incomplete")
    quad = (read_pinned(args.quad_evidence, args.quad_evidence_sha256, "quad evidence", private.REPLAY_LIMIT)
            if args.quad_evidence else None)
    require((args.fixture_source is None) == (args.fixture_source_sha256 is None) and
            (args.fixture_derivation_record is None) == (args.fixture_derivation_record_sha256 is None),
            "fixture source/derivation pin pair incomplete")
    if args.quad_evidence:
        require(args.fixture_source_sha256 == INPUT_SHA, "quad original fixture pin is not the approved 48 kHz source")
    raw = produce(receipt, observed, raws, schedule, source, audio,
                  args.source_trace_sha256, args.tools_dir, quad,
                  args.quad_evidence.parent if args.quad_evidence else None,
                  args.fixture_source, args.fixture_derivation_record,
                  args.fixture_derivation_record_sha256, args.fixture_derived_dir)
    args.out.write_bytes(raw)
    print(f"a2_capture_sha256={sha(raw)} lanes={len(raws)} review=required")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (ValueError, KeyError, OSError, TypeError, IndexError, AttributeError, OverflowError, RecursionError):
        print("live_a2_capture_producer=failed invalid capture evidence", file=sys.stderr)
        raise SystemExit(1)
