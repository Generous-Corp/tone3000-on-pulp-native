#!/usr/bin/env python3
"""Validate one offline, active A2 admission receipt.

Use only a separately approved --manifest-sha256, never a digest obtained
from the candidate itself. Obtain --expected-record-sha256 from the
independently verified calibration handoff for the packaged host and tier.
The approver binds a completed capture to the
expected renderer, source and serialized model, hw.model, kern.osversion
and compiled approval table. Supply --expected-child-index independently
from the intended fixture selection, never from the capture. It is the
zero-based child in the serialized model (zero for a standalone WaveNet).

Manifest (exact keys, UTF-8 JSON):
  rate, block, frames, instances, gpu_stages, cpu_reference_chain_delay, selected_child_index
  (integers), tier (Lite/Full), hw_model and os_build (strings),
  sha256 (object with renderer, model, serialized_model, record, input,
  log, cpu_log, timing and deadline, plus cpu_timing and cpu_deadline
  together for paced CPU), rows (ordered array).
  gpu_stages must be exactly one active A2 stage per lane.
Each row has index (integer starting at 0), provider_admitted (true),
record_filename, record_sha256, serialized_model_sha256, tier, selected_child_index,
cpu_sha256, gpu_sha256, control_sha256, control_log_sha256, control_input_sha256
and control_output_sha256.
All digests are lowercase hex. Place the approved calibration JSON beside the manifest
as <hw_model>-<os_build>-<lowercase tier>.json.

Supply plain headless stdout (paced GPU, no shadow report), GPU timing
and deadline files, and both CPU reference sidecars if paced. Supply separate files
for each role. All WAVs are full-length stereo Float32 with whole host
callbacks. Pad the stimulus with at least the total latency in zeros.
Each isolated CPU control must reproduce its CPU lane byte-for-byte. Renderer
events also carry SHA-256 identities of canonical interleaved Float32 payloads.
The payload is frame-major stereo samples, with each sample encoded as its
little-endian IEEE-754 binary32 bytes and no WAV header.
Supply its single-instance stdout via --cpu-control-log in lane order.
Both reference and isolated CPU logs must report a2_control, never admission.
Four-instance A2 rows include completed_blocks. CPU counts must be zero.
GPU completions must lie between delivery and submission and cannot decrease
between snapshots of the same worker.
Pin the primary input WAV and derive every extra lane with the renderer's
deterministic Walsh-coded Float32 excitation. Pin each derived control input
and its output. Four lanes require resolvable mono signal in all four frame
phases modulo four. In each phase the weakest modulation (5/64 of the
mono peak) must exceed -95 dB relative to full scale or the input peak,
whichever is greater. Supply each option once, listing lane files in order.
Use --reference-chain-delay 512 per stage (summed) on CPU and controls
for converted rates or tails that would extend beyond an undelayed render.
At 48 kHz a raw CPU reference is accepted only with zero suffix padding
for the entire shift. Choose a fresh report path for each validation.
"""

from __future__ import annotations

import argparse
import hashlib
import itertools
import json
import math
import os
import re
import struct
from typing import Optional
from pathlib import Path

from a2_nam_identity import MAX_NAM_BYTES, selected_model_identity

DBFS_LIMIT = -95.0
PARITY_LIMIT = 10 ** (DBFS_LIMIT / 20)
MAX_AUDIO_FRAMES = 1 << 20
MAX_EVIDENCE_BYTES = 64 << 20
# A 32-frame stereo callback spans 64 channel samples. Windows half that
# length with a 16-sample stride fit wholly inside any such excited span.
RANK_WINDOW = 32
MODEL_RATE = 48000
QUANTUM = 128
LEAD = 3
STAGE_DELAY = (LEAD + 1) * QUANTUM
ACTIVE_A2_STAGES_PER_LANE = 1
CONVERSION = {44100: 29, 48000: 0, 96000: 76}
WAV_HEADER = struct.Struct("<4sI8sIHHIIHH4sI")
CALIBRATION_SCHEMA = "pulp.gpu-a2-calibration"
CALIBRATION_SCHEMA_VERSION = 1
CALIBRATION_MAX_BYTES = 1 << 20
CALIBRATION_CELLS = {(hz, block, 4) for hz in CONVERSION for block in (32, 64, 128)} | {
    (hz, 128, 1) for hz in CONVERSION
}
CALIBRATION_CAPACITY = 4
CALIBRATION_WARMUP = 375
RESERVE_NS_PER_US = 1200  # 20% over the slower of the single and four-stream measurements
CALIBRATION_MIN_CALLBACKS = 10_000
CALIBRATION_MIN_QUANTA_PER_INSTANCE = 112_500
CALIBRATION_SLOTS = 3

HOST_RE = re.compile(
    r"host_rate=(?P<rate>[0-9]+) total_latency_samples=(?P<latency>[0-9]+) "
    r"gpu_stages=(?P<stages>[0-9]+) reference_chain_delay=(?P<reference>[0-9]+) "
    r"a2_lite_stages=(?P<lite>[0-9]+) a2_full_stages=(?P<full>[0-9]+) "
    r"active_a2_gpu_stages=(?P<active>[0-9]+) a2_refusal=(?P<refusal>[a-z0-9_]+)"
)
COUNTER_RE = re.compile(
    r"gpu_blocks=(?P<gpu>[0-9]+) fallback_blocks=(?P<fallback>[0-9]+) "
    r"completed_blocks=(?P<completed>[0-9]+) recovery_reason=(?P<recovery>[0-9]+) "
    r"added_latency_samples=(?P<added>[0-9]+)"
    r"(?: dropout_blocks=(?P<dropouts>[0-9]+) protected_cpu_blocks=(?P<protected>[0-9]+))?"
)
INSTANCE_RE = re.compile(
    r"instance_gpu index=(?P<index>[0-9]+) stages=(?P<stages>[0-9]+) "
    r"blocks=(?P<blocks>[0-9]+) fallback=(?P<fallback>[0-9]+) "
    r"completed_blocks=(?P<completed>[0-9]+)"
    r"(?: dropout_blocks=(?P<dropouts>[0-9]+) protected_cpu_blocks=(?P<protected>[0-9]+))? "
    r"a2_lite_stages=(?P<lite>[0-9]+) a2_full_stages=(?P<full>[0-9]+) "
    r"active_a2_gpu_stages=(?P<active>[0-9]+) a2_refusal=(?P<refusal>[a-z0-9_]+)"
)
AGGREGATE_RE = re.compile(
    r"instances=(?P<instances>[0-9]+) gpu_instances=(?P<gpu_instances>[0-9]+) "
    r"total_gpu_blocks=(?P<gpu>[0-9]+) total_fallback_blocks=(?P<fallback>[0-9]+) "
    r"callback_overruns=(?P<overruns>[0-9]+)"
    r"(?: total_dropout_blocks=(?P<dropouts>[0-9]+) total_protected_cpu_blocks=(?P<protected>[0-9]+))?"
)
DEADLINE_RE = re.compile(
    r"scheduled_deadline_misses=(?P<misses>[0-9]+) "
    r"max_callback_start_delay_ns=(?P<start>[0-9]+) "
    r"max_completion_lateness_ns=(?P<late>[0-9]+)"
)
HEADER_RE = re.compile(
    r"a2_renderer_header role=(?P<role>admission|reference|isolated) "
    r"host_rate=(?P<rate>[0-9]+) host_block_frames=(?P<block>[0-9]+) "
    r"instance_count=(?P<instances>[0-9]+)"
)
TRACE_RE = re.compile(
    r"a2_timing_trace role=(?P<role>admission|reference|isolated) "
    r"callback_count=(?P<count>[0-9]+) timing_sha256=(?P<timing>[0-9a-f]{64}) "
    r"deadline_sha256=(?P<deadline>[0-9a-f]{64})"
)
CALLBACK_OVERRUN_RE = re.compile(r"callback_overruns=(?P<overruns>[0-9]+)")
SELECTION = (
    r"serialized_model_sha256=(?P<model_sha>[0-9a-f]{64}) "
    r"tier=(?P<tier>Lite|Full) selected_child_index=(?P<selected_child_index>0|[1-9][0-9]*)"
)
PAYLOADS = (r"input_sha256=(?P<input_sha>[0-9a-f]{64}) "
            r"output_sha256=(?P<output_sha>[0-9a-f]{64}) ")
CONTROL_RE = re.compile(r"a2_control index=(?P<index>[0-9]+) "
                        r"role=(?P<role>isolated|reference) " + PAYLOADS + SELECTION)
ADMISSION_RE = re.compile(
    r"a2_admission index=(?P<index>[0-9]+) " + PAYLOADS + r"record_filename=(?P<record>\S+) "
    r"record_sha256=(?P<record_sha>[0-9a-f]{64}) "
    + SELECTION + r" provider_admitted=(?P<admitted>[01])"
)


def regular(path: Path, label: str) -> Path:
    if path.is_symlink() or not path.is_file():
        raise ValueError(f"{label} must be a regular file: {path}")
    return path


def _optional_zero(fields: dict, *keys: str) -> None:
    if any(fields.get(key, 0) != 0 for key in keys):
        raise ValueError(f"nonzero protected/fallback delivery counters: {fields}")


def float32(value: float) -> float:
    return struct.unpack("<f", struct.pack("<f", value))[0]


def lane_scale(lane: int, frame: int, instances: int) -> float:
    """Match render-model.cpp's real-input excitation, including Float32 rounding."""
    if lane == 0:
        return 1.0
    base = float32(1.0 - float32(lane) / float32(2 * instances))
    bits = lane & (frame & 63)
    sign = -1.0 if bin(bits).count("1") & 1 else 1.0
    modulation = float32(1.0 + float32(0.125 * sign))
    return float32(base * modulation)


def lane_input_values(values: list[float], lane: int, instances: int) -> list[float]:
    return [float32(value * lane_scale(lane, frame // 2, instances))
            for frame, value in enumerate(values)]


def require_full_rank_excitation(values: list[float]) -> None:
    # For lanes 1..3, subtract gain * lane 0 and divide by gain / 8.
    # The resulting columns (including lane 0) are the four orthogonal
    # Walsh codes times the source. Thus we need signal in EVERY phase,
    # even after Processor::gateInput folds stereo to mono. Don't count
    # Float32 rounding noise as an additional independent direction.
    peaks = [0.0] * 4
    for frame in range(len(values) // 2):
        mono = (values[2 * frame] + values[2 * frame + 1]) * 0.5
        phase = frame % 4
        peaks[phase] = max(peaks[phase], abs(mono))
    # Require even the smallest modulation (lane 3) to clear the parity
    # floor, relative to full scale or the source peak if it is hotter.
    floor = PARITY_LIMIT * max(1.0, max(map(abs, values)))
    if min(peaks) * (0.625 / 8) <= floor:
        raise ValueError("insufficient four-lane rank: weak or missing Walsh phase")


def reject_neighboring_mix(cpu_lanes: list[list[float]], gpu_lanes: list[list[float]],
                           shift: int, total: int, rate: int) -> None:
    for index in range(1, len(gpu_lanes) - 1):
        mixed = [float32((left + right) / 2)
                 for left, right in zip(gpu_lanes[index - 1], gpu_lanes[index + 1])]
        try:
            compare_audio(cpu_lanes[index], mixed, shift, total, rate)
        except ValueError:
            continue
        raise ValueError(f"GPU lane {index} is a neighboring lane mix")


def parse_timing(timing: bytes, deadline: bytes, rate: int, frames: int, block: int) -> dict:
    durations = timing.decode("ascii").splitlines()
    rows = deadline.decode("ascii").splitlines()
    expected = (frames + block - 1) // block
    if len(durations) != expected or len(rows) != expected:
        raise ValueError(f"timing/deadline row count mismatch: {len(durations)}/{len(rows)} expected {expected}")
    values, starts, slacks = [], [], []
    for index, (duration_text, row) in enumerate(zip(durations, rows)):
        if not re.fullmatch(r"[0-9]+", duration_text):
            raise ValueError(f"invalid callback timing at row {index}")
        match = re.fullmatch(r"([0-9]+) (-?[0-9]+) ([0-9]+) (-?[0-9]+)", row)
        if not match:
            raise ValueError(f"invalid callback deadline at row {index}")
        elapsed, start, budget, slack = map(int, match.groups())
        frame = index * block
        count = min(block, frames - frame)
        expected_budget = int(float(frame + count) / rate * 1_000_000_000) - int(float(frame) / rate * 1_000_000_000)
        if elapsed != int(duration_text) or elapsed <= 0 or start < 0 or budget != expected_budget:
            raise ValueError(f"inconsistent callback budget at row {index}")
        if slack != budget - start - elapsed or slack < 0 or elapsed * rate > count * 1_000_000_000:
            raise ValueError(f"late callback at row {index}")
        values.append(elapsed)
        starts.append(start)
        slacks.append(slack)
    ordered = sorted(values)
    percentile = lambda fraction: ordered[min(len(ordered) - 1, int((len(ordered) - 1) * fraction))]
    return {
        "callback_count": expected,
        "callback_max_ns": max(values),
        "callback_p50_ns": percentile(.50),
        "callback_p95_ns": percentile(.95),
        "callback_p99_ns": percentile(.99),
        "max_callback_start_delay_ns": max(starts),
        "minimum_callback_slack_ns": min(slacks),
    }


def strict_object(data: bytes) -> dict:
    def unique(pairs):
        result = {}
        for key, value in pairs:
            if key in result:
                raise ValueError(f"duplicate JSON key {key!r}")
            result[key] = value
        return result

    def finite(token):
        value = float(token)
        if not math.isfinite(value):
            raise ValueError("nonfinite JSON number")
        return value

    obj = json.loads(data.decode("utf-8"), object_pairs_hook=unique,
                     parse_float=finite, parse_constant=finite)
    if not isinstance(obj, dict) or not obj:
        raise ValueError("expected a nonempty JSON object")
    return obj


def check_hash(value: str) -> None:
    if not isinstance(value, str) or not re.fullmatch("[0-9a-f]{64}", value):
        raise ValueError("invalid SHA-256 pin")


def _required_object(value: object, keys: set[str], label: str) -> dict:
    if not isinstance(value, dict) or set(value) != keys:
        raise ValueError(f"invalid {label} schema")
    return value


def _text(value: object, label: str, maximum: int = 256) -> str:
    if not isinstance(value, str) or not value or len(value.encode("utf-8")) > maximum:
        raise ValueError(f"invalid {label}")
    return value


def _uint(value: object, label: str, maximum: int = (1 << 63) - 1, positive: bool = False) -> int:
    if type(value) is not int or value < 0 or value > maximum or (positive and value == 0):
        raise ValueError(f"invalid {label}")
    return value


def _hex(value: object, label: str, digits: int) -> str:
    value = _text(value, label, digits)
    if not re.fullmatch(f"[0-9a-f]{{{digits}}}", value) or value == "0" * digits:
        raise ValueError(f"invalid {label}")
    return value


def _percentile(counts: list[tuple[int, int]], total: int, percent: int) -> int:
    rank = total // 100 * percent + (total % 100 * percent + 99) // 100
    seen = 0
    for time, count in counts:
        seen += count
        if seen >= rank:
            return time
    return counts[-1][0]


def nominal_budget_ns(rate: int, block: int) -> int:
    """Absolute upper bound on the delivery budget, before measured host jitter."""
    brought = block * MODEL_RATE
    needed = rate * QUANTUM
    between = max(1, needed // brought)
    most = (brought + needed - 1) // needed
    # prepareCallbackTiming rounds each producer gap after grouping all
    # callbacks that close one quantum. Pulp's SteadyHost separately floors
    # one host period before multiplying. Its delivery_deadline_ns takes
    # the larger promise. This nominal ceiling cannot admit a measured cell.
    producer_gap_ns = (between * block * 1_000_000_000) // rate
    host_period_ns = (block * 1_000_000_000) // rate
    producer_budget_ns = (LEAD // most) * producer_gap_ns
    steady_budget_ns = (LEAD * needed // brought) * host_period_ns
    return max(producer_budget_ns, steady_budget_ns)


def measured_callbacks(rate: int, block: int, measured: int) -> int:
    # Pulp counts only callbacks that submit at least one measured quantum.
    # When every callback submits, both endpoints can contain two quanta.
    brought, needed = block * MODEL_RATE, rate * QUANTUM
    if brought <= needed:
        return measured

    def submission(quantum: int) -> int:
        return (quantum * needed + brought - 1) // brought

    return submission(CALIBRATION_WARMUP + measured) - submission(CALIBRATION_WARMUP + 1) + 1


def failed_submission_bounds(rate: int, block: int, callbacks: int) -> tuple[int, int]:
    """Count complete submissions and the last possibly refused callback per lane."""
    limit = CALIBRATION_MIN_QUANTA_PER_INSTANCE
    if callbacks > measured_callbacks(rate, block, limit):
        raise ValueError("failed calibration exceeds producer callback count")
    brought, needed = block * MODEL_RATE, rate * QUANTUM
    if brought <= needed:
        return callbacks, min(limit, callbacks + 1)
    # At 44.1 kHz / 128 the exact phase determines whether the *next*
    # callback can submit a second quantum. Warmup never enters the histogram.
    first = ((CALIBRATION_WARMUP + 1) * needed - 1) // brought

    def submitted(count: int) -> int:
        return min(limit, (first + count) * brought // needed - CALIBRATION_WARMUP) if count else 0

    return submitted(callbacks), submitted(callbacks + 1)


def _check_failed_counts(rate: int, block: int, lanes: int, callbacks: int,
                         deliveries: int, missed: int, late: int, invalid: int) -> None:
    # All streams share one callback counter. The producer stops at its first
    # error and drains at most three outstanding submissions per stream.
    sent, end = failed_submission_bounds(rate, block, callbacks)
    terminal = end - sent
    counted = sent * lanes
    slots = CALIBRATION_SLOTS * lanes
    # A return may be wrong and late, but it cannot also be missing.
    # Only a refused submission can consume a count outside the slots.
    outstanding = missed + max(invalid, late)
    if (not outstanding or late > deliveries or outstanding > slots + 1
            or max(late, invalid) > slots):
        raise ValueError("failed cell counters exceed observation bounds")

    # The record omits the refusal flag. Try an ordinary drain, then each
    # possible prefix of the uncounted final callback (at most eight).
    # A lane that didn't submit yet can still have all three warmup slots.
    # Since submissions are interleaved, lane totals differ by at most one.
    # Every measured quantum displaces one possible warmup until all slots
    # are measured. Invalid returns not in the histogram also use warmup.
    def possible(submitted: int, refusal: int) -> bool:
        if outstanding - refusal > slots or submitted < deliveries:
            return False
        missing_warmup = missed - refusal - (submitted - deliveries)
        unbinned_invalid = max(0, invalid - deliveries)
        return (missing_warmup >= 0 and
                missing_warmup + unbinned_invalid <= max(0, slots - submitted))

    if possible(counted, 0):
        return
    if missed and any(possible(counted + prefix, 1) for prefix in range(terminal * lanes)):
        return
    raise ValueError("failed cell delivery count outside paced callback bounds")


def parse_calibration_record(data: bytes, approved: dict, tier: str, rate: int,
                             block: int, instances: int) -> dict:
    """Mirror Pulp's strict A2 record reader and its admission identity gates."""
    if len(data) == 0 or len(data) > CALIBRATION_MAX_BYTES:
        raise ValueError("invalid calibration record size")
    root = strict_object(data)
    _required_object(root, {"schema", "schema_version", "synthetic", "measured_at", "sdk",
                            "machine", "gpu", "model", "cells"}, "calibration record")
    if (root["schema"] != CALIBRATION_SCHEMA or type(root["schema_version"]) is not int or
            root["schema_version"] != CALIBRATION_SCHEMA_VERSION):
        raise ValueError("unsupported calibration record schema")
    if type(root["synthetic"]) is not bool or root["synthetic"]:
        raise ValueError("synthetic calibration cannot establish active A2 admission")
    _text(root["measured_at"], "calibration timestamp")

    sdk = _required_object(root["sdk"], {"revision", "modified", "dawn_revision", "a2_program_sha256"}, "calibration SDK")
    _hex(sdk["revision"], "SDK revision", 40)
    if type(sdk["modified"]) is not bool or sdk["modified"]:
        raise ValueError("modified SDK calibration is not approved")
    _hex(sdk["dawn_revision"], "Dawn revision", 40)
    _hex(sdk["a2_program_sha256"], "A2 program digest", 64)

    machine = _required_object(root["machine"], {"hardware_model", "macos_build"}, "calibration machine")
    if (_text(machine["hardware_model"], "calibration hardware") != approved["hw_model"] or
            _text(machine["macos_build"], "calibration OS build") != approved["os_build"]):
        raise ValueError("calibration host identity disagrees with approved record identity")

    gpu = _required_object(root["gpu"], {"name", "vendor_id", "device_id", "native_device_id",
                                          "native_authenticated", "registry_id"}, "calibration GPU")
    _text(gpu["name"], "calibration GPU name")
    _uint(gpu["vendor_id"], "calibration GPU vendor", (1 << 32) - 1, positive=True)
    _uint(gpu["device_id"], "calibration GPU device")
    _uint(gpu["native_device_id"], "calibration native GPU device")
    if gpu["native_authenticated"] is not True or gpu["device_id"] != gpu["native_device_id"]:
        raise ValueError("calibration GPU identity is not authenticated")
    _text(gpu["registry_id"], "calibration GPU registry")

    model = _required_object(root["model"], {"kind", "sample_rate", "block_size", "slots"}, "calibration model")
    if model["kind"] != tier.lower() or _uint(model["sample_rate"], "calibration model rate", positive=True) != MODEL_RATE:
        raise ValueError("calibration model identity disagrees with approved tier")
    if (_uint(model["block_size"], "calibration model block", positive=True) != QUANTUM or
            _uint(model["slots"], "calibration model slots", positive=True) != CALIBRATION_SLOTS):
        raise ValueError("calibration model shape disagrees with A2 provider")

    cells = root["cells"]
    if not isinstance(cells, list) or len(cells) != len(CALIBRATION_CELLS):
        raise ValueError("invalid calibration cells")
    qualified = {}
    failed_cells = set()
    for cell in cells:
        cell = _required_object(cell, {"host_sample_rate", "host_block_size", "instances", "paced_callbacks",
                                       "delivery_us", "summary", "missed", "late", "invalid", "passed"},
                                "calibration cell")
        host = (_uint(cell["host_sample_rate"], "calibration host rate", positive=True),
                _uint(cell["host_block_size"], "calibration host block", positive=True),
                _uint(cell["instances"], "calibration instances", positive=True))
        if host in qualified or host in failed_cells or host not in CALIBRATION_CELLS:
            raise ValueError("unexpected or duplicate calibration cell")
        _uint(cell["paced_callbacks"], "calibration callback count")
        samples = cell["delivery_us"]
        if not isinstance(samples, list):
            raise ValueError("invalid calibration delivery samples")
        counts = []
        total_quanta = 0
        previous = 0
        for item in samples:
            if not isinstance(item, list) or len(item) != 2:
                raise ValueError("invalid calibration delivery sample")
            time, count = (_uint(item[0], "calibration delivery time", positive=True),
                           _uint(item[1], "calibration delivery count", (1 << 32) - 1, True))
            if time <= previous:
                raise ValueError("calibration delivery times are not increasing")
            previous = time
            counts.append((time, count))
            total_quanta += count
        summary = _required_object(cell["summary"], {"quanta", "worst_us", "p95_us", "p99_us"},
                                   "calibration summary")
        summary_values = tuple(_uint(summary[key], f"calibration summary {key}") for key in
                               ("quanta", "worst_us", "p95_us", "p99_us"))
        missed, late, invalid = (_uint(cell[key], f"calibration {key}") for key in ("missed", "late", "invalid"))
        if type(cell["passed"]) is not bool:
            raise ValueError("invalid calibration pass state")
        expected_summary = ((total_quanta, counts[-1][0], _percentile(counts, total_quanta, 95),
                             _percentile(counts, total_quanta, 99)) if counts else (0, 0, 0, 0))
        if summary_values != expected_summary:
            raise ValueError("calibration summary disagrees with delivery samples")
        if cell["passed"] == bool(missed or late or invalid):
            raise ValueError("invalid calibration pass state")
        callbacks = cell["paced_callbacks"]
        if cell["passed"]:
            measured, remainder = divmod(total_quanta, host[2])
            if (remainder or measured < CALIBRATION_MIN_QUANTA_PER_INSTANCE or
                    callbacks < CALIBRATION_MIN_CALLBACKS or
                    callbacks != measured_callbacks(host[0], host[1], measured)):
                raise ValueError("calibration host cell is not independently qualified")
            qualified[host] = summary["worst_us"]
            continue

        _check_failed_counts(*host, callbacks, total_quanta, missed, late, invalid)
        failed_cells.add(host)

    # A2Host always prepares for the process capacity, even with one lane.
    # Single-stream delivery can be slower. The provider also requires the
    # single-stream calibration at this rate regardless of the current block.
    if (rate, 128, 1) in failed_cells:
        raise ValueError("failed calibration single-stream baseline for this rate")
    if (rate, block, CALIBRATION_CAPACITY) in failed_cells:
        raise ValueError("failed calibration four-stream cell for this rate and block")
    if instances not in (1, CALIBRATION_CAPACITY) or (rate, block, CALIBRATION_CAPACITY) not in qualified:
        raise ValueError("calibration does not cover the approved host cell")
    # Match A2TimingSelection.hpp. Full 101 missed a deadline on this
    # target. A later successful record cannot qualify either lane count.
    if (machine["hardware_model"], machine["macos_build"], model["kind"], rate, block) == (
            "MacBookPro18,4", "26C62", "full", 48000, 64):
        raise ValueError("earlier calibration failed for this host cell")
    single = qualified[rate, 128, 1]
    four = qualified[rate, block, CALIBRATION_CAPACITY]
    required = max(single, four) * RESERVE_NS_PER_US
    nominal = nominal_budget_ns(rate, block)
    if required >= nominal:
        raise ValueError("calibration leaves no submission margin before the nominal deadline")
    return dict(sdk=sdk, machine=machine, gpu=gpu, model=model, streams=CALIBRATION_CAPACITY,
                measured_at=root["measured_at"], single_worst_us=single, four_worst_us=four,
                required_ns=required, nominal_budget_ns=nominal)


class Evidence:
    """Parse the same bytes that passed the digest check."""

    def __init__(self):
        self.provenance = {}
        self.identities = set()

    def read(self, key: str, path: Path, expected: str, *, digest_only=False, byte_limit=None) -> bytes:
        check_hash(expected)
        with regular(path, key).open("rb") as stream:
            stat = os.fstat(stream.fileno())
            identity = (stat.st_dev, stat.st_ino)
            if identity in self.identities or not stat.st_size:
                raise ValueError(f"empty or reused evidence file: {key}")
            self.identities.add(identity)
            if stat.st_size > MAX_EVIDENCE_BYTES:
                raise ValueError(f"evidence too large: {key}")
            if byte_limit is not None and stat.st_size > byte_limit:
                raise ValueError(f"evidence too large: {key}")
            if digest_only:
                data = b""
                digest = hashlib.sha256()
                for chunk in iter(lambda: stream.read(1024 * 1024), b""):
                    digest.update(chunk)
                actual = digest.hexdigest()
            else:
                data = stream.read() if byte_limit is None else stream.read(byte_limit + 1)
                if byte_limit is not None and len(data) > byte_limit:
                    raise ValueError(f"evidence too large: {key}")
                actual = hashlib.sha256(data).hexdigest()
        if actual != expected:
            raise ValueError(f"{key} hash mismatch")
        self.provenance[key] = {"path": str(path), "sha256": actual}
        return data


def approved_manifest(data: bytes, fixture: dict, paced_cpu: bool) -> dict:
    obj = strict_object(data)
    if set(obj) != set(fixture) | {"hw_model", "os_build", "sha256", "rows", "frames",
                                  "cpu_reference_chain_delay"}:
        raise ValueError("invalid manifest schema")
    for key, value in fixture.items():
        if type(obj[key]) is not type(value) or obj[key] != value:
            raise ValueError(f"manifest disagrees with {key}")
    if type(obj["frames"]) is not int or type(obj["cpu_reference_chain_delay"]) is not int:
        raise ValueError("invalid frame count or CPU reference delay")
    if not 0 < obj["frames"] <= MAX_AUDIO_FRAMES:
        raise ValueError("invalid or unbounded frame count")
    pins = obj["sha256"]
    keys = {"renderer", "model", "serialized_model", "record", "input", "log", "cpu_log", "timing", "deadline"}
    if paced_cpu:
        keys.update(("cpu_timing", "cpu_deadline"))
    if not isinstance(pins, dict) or set(pins) != keys:
        raise ValueError("missing or unexpected evidence pins")
    for digest in pins.values():
        check_hash(digest)

    # Match A2CalibrationResources.hpp recordId(), including HostText limits.
    model, build = obj["hw_model"], obj["os_build"]
    if (not isinstance(model, str) or len(model) >= 64 or
            not re.fullmatch("[a-zA-Z]+[0-9]+,[0-9]+", model) or
            not isinstance(build, str) or len(build) >= 64 or
            not re.fullmatch("[0-9]+[A-Z][0-9]+[a-z]?", build)):
        raise ValueError("invalid calibration host identity")
    filename = f"{model}-{build}-{obj['tier'].lower()}.json"
    rows = obj["rows"]
    if not isinstance(rows, list) or len(rows) != obj["instances"]:
        raise ValueError("missing admission manifest rows")
    audio_keys = {"cpu_sha256", "gpu_sha256", "control_sha256", "control_input_sha256",
                  "control_output_sha256"}
    for i, row in enumerate(rows):
        expected = dict(index=i, record_filename=filename, record_sha256=pins["record"],
                        serialized_model_sha256=pins["serialized_model"], tier=obj["tier"],
                        selected_child_index=obj["selected_child_index"], provider_admitted=True)
        if (not isinstance(row, dict) or set(row) != set(expected) | audio_keys | {"control_log_sha256"} or
                any(type(row[k]) is not type(value) or row[k] != value for k, value in expected.items())):
            raise ValueError(f"invalid admission identity for lane {i}")
        check_hash(row["control_log_sha256"])
        for key in audio_keys:
            check_hash(row[key])
        if row["control_sha256"] != row["cpu_sha256"]:
            raise ValueError(f"isolated control differs from CPU lane {i}")
    for key in audio_keys:
        if len({row[key] for row in rows}) != len(rows):
            raise ValueError(f"duplicate lane evidence: {key}")
    return obj


def model_quanta(frames: int, rate: int, block: int) -> int:
    # ChainRate uses ResamplingContainer<float, 2, 12>. At 96k the
    # per-callback cap is exactly block/2. At 44.1k Reset preloads 27
    # host frames and pops 15 model frames. PopBlock runs while phase
    # exceeds 13, leaving (27 - 13)*160 - 15*147 = 35 phase units.
    if rate == 44100:
        cap = (block * 160 + 146) // 147
        model_frames = min(frames // block * cap, (frames * 160 + 35 + 146) // 147)
    else:
        model_frames = frames * MODEL_RATE // rate
    return model_frames // QUANTUM


def parse_log(data: bytes, approved: dict, *, gpu: bool, total: int, added: int,
              submitted: int, due: int, role: str, trace_required: bool,
              isolated: bool = False) -> dict:
    # Only plain renderer stdout is evidence. Consume every line, including
    # malformed duplicates, mixed CPU/GPU messages and protection diagnostics.
    patterns = {"header": HEADER_RE, "host": HOST_RE, "callback": CALLBACK_OVERRUN_RE, "instances": INSTANCE_RE,
                "aggregate": AGGREGATE_RE}
    if gpu:
        patterns.update(delivery=COUNTER_RE, admission=ADMISSION_RE)
    else:
        patterns["control"] = CONTROL_RE
    if gpu or isolated or "cpu_timing" in approved["sha256"]:
        patterns["deadline"] = DEADLINE_RE
    # Isolated controls may be paced as well. Their renderer emits a trace row
    # when timing sidecars are requested, but this validator receives only the
    # shared GPU sidecars. Validate the row shape and callback count when it is
    # present, while retaining the clean deadline summary gate below.
    if trace_required or isolated:
        patterns["trace"] = TRACE_RE
    parsed = {key: [] for key in patterns}
    for line in data.decode("ascii").splitlines():
        for key, pattern in patterns.items():
            match = pattern.fullmatch(line)
            if match:
                parsed[key].append({
                    name: value if name in ("tier", "record", "model_sha", "record_sha", "refusal",
                                            "role", "input_sha", "output_sha", "timing", "deadline")
                    else int(value) for name, value in match.groupdict().items() if value is not None
                })
                break
        else:
            raise ValueError(f"malformed or unexpected renderer row: {line!r}")

    def one(key):
        if len(parsed[key]) != 1:
            raise ValueError(f"expected exactly one {key} row")
        return parsed[key][0]

    header = one("header")
    expected_header = dict(role=role, rate=approved["rate"], block=approved["block"],
                           instances=1 if isolated else approved["instances"])
    if header != expected_header:
        raise ValueError(f"renderer header disagrees with approved cell or role: {header}")
    result = dict(header=header)
    if trace_required:
        trace = one("trace")
        if trace["role"] != role:
            raise ValueError("timing trace role disagrees with renderer header")
        result["trace"] = trace
    elif isolated and parsed["trace"]:
        trace = one("trace")
        expected_callbacks = (approved["frames"] + approved["block"] - 1) // approved["block"]
        if trace["role"] != role or trace["count"] != expected_callbacks:
            raise ValueError("isolated timing trace disagrees with renderer cell")
        result["trace"] = trace

    instances = 1 if isolated else approved["instances"]
    stages = approved["gpu_stages"]
    tier = approved["tier"]
    active = stages if gpu else 0
    expected = dict(stages=active, active=active, refusal="none",
                    lite=stages if tier == "Lite" else 0, full=stages if tier == "Full" else 0)
    host = one("host")
    if host != dict(expected, rate=approved["rate"], latency=total if gpu else CONVERSION[approved["rate"]],
                    reference=0 if gpu else approved["cpu_reference_chain_delay"]):
        raise ValueError(f"unexpected host rate, latency, reference delay or A2 status: {host}")
    callback = one("callback")
    if callback["overruns"]:
        raise ValueError("callback overruns")
    lanes = parsed["instances"]
    if len(lanes) != (instances if instances > 1 else 0) or len(parsed["aggregate"]) != int(instances > 1):
        raise ValueError("unexpected or missing instance or aggregate rows")
    blocks = due if gpu else 0
    max_completed = submitted if gpu else 0
    result.update(host=host, callback_overruns=[callback["overruns"]], instances=lanes)
    for i, lane in enumerate(lanes):
        _optional_zero(lane, "dropouts", "protected", "fallback")
        if (lane["index"] != i or lane["blocks"] != blocks or
                not blocks <= lane["completed"] <= max_completed or
                any(lane[k] != v for k, v in expected.items())):
            raise ValueError(f"invalid instance row {i}")
    if instances > 1:
        aggregate = one("aggregate")
        _optional_zero(aggregate, "dropouts", "protected", "fallback", "overruns")
        if (aggregate["instances"] != instances or aggregate["gpu_instances"] != (instances if gpu else 0)
                or aggregate["gpu"] != instances * blocks):
            raise ValueError("invalid aggregate delivery")
        result["aggregate"] = aggregate
    # An isolated control proves selection and audio only. If paced, its
    # summary must still be unique and clean, independent of CPU reference pacing.
    if "deadline" in patterns and (not isolated or "trace" in result or parsed["deadline"]):
        deadline = one("deadline")
        if deadline["misses"] or deadline["late"]:
            raise ValueError("late callback summary")
        # frameTime subtracts two truncated absolute times, so the longest
        # whole callback can get the ceiling. Even it needs >= 1 ns to run.
        if deadline["start"] * approved["rate"] >= approved["block"] * 1_000_000_000:
            raise ValueError("callback start delay leaves no time before deadline")
        result["deadline"] = deadline
    selections = [dict(index=i, model_sha=approved["sha256"]["serialized_model"], tier=tier,
                       selected_child_index=approved["selected_child_index"]) for i in range(instances)]
    if not gpu:
        expected_role = "isolated" if isolated else "reference"
        if (len(parsed["control"]) != len(selections) or
                any({key: row[key] for key in selections[0]} != expected or
                    row["role"] != expected_role
                    for row, expected in zip(parsed["control"], selections))):
            raise ValueError("missing, duplicate or unapproved A2 control selection")
        return dict(result, control=parsed["control"])

    counters = one("delivery")
    _optional_zero(counters, "fallback", "recovery", "dropouts", "protected")
    if (counters["gpu"] != due or not due <= counters["completed"] <= submitted
            or counters["added"] != added):
        raise ValueError(f"invalid GPU counters or added latency: {counters}")
    # render-model snapshots the primary, then collects instance zero again.
    if lanes and lanes[0]["completed"] < counters["completed"]:
        raise ValueError("GPU completion count decreased between primary and instance zero")
    admission = sorted(parsed["admission"], key=lambda row: row["index"])
    expected_rows = [dict(selection, record=row["record_filename"], record_sha=row["record_sha256"], admitted=1)
                     for selection, row in zip(selections, approved["rows"])]
    if (len(admission) != len(expected_rows) or
            any({key: row[key] for key in expected} != expected for row, expected in zip(admission, expected_rows))):
        raise ValueError("missing, duplicate or unapproved A2 admission rows")
    return dict(result, delivery=counters, admission=admission)


def samples(data: bytes, rate: int, frames: int) -> list[float]:
    # Exact renderer layout. PCM32, extensions, partial or extra data and
    # independently incorrect RIFF and data lengths are all disallowed.
    size = frames * 8
    if len(data) != size + WAV_HEADER.size or WAV_HEADER.unpack_from(data) != (
            b"RIFF", size + 36, b"WAVEfmt ", 16, 3, 2, rate, rate * 8, 8, 32, b"data", size):
        raise ValueError("expected full-length renderer stereo Float32 WAV")
    values = [v for (v,) in struct.iter_unpack("<f", memoryview(data)[WAV_HEADER.size:])]
    if not all(map(math.isfinite, values)):
        raise ValueError("nonfinite WAV samples")
    return values


def canonical_interleaved_payload(values: list[float]) -> bytes:
    """Return frame-major Float32 bytes with an explicit little-endian encoding."""
    return b"".join(struct.pack("<f", value) for value in values)


def payload_sha256(values: list[float]) -> str:
    return hashlib.sha256(canonical_interleaved_payload(values)).hexdigest()


def require_wet_effect(output: list[float], dry: list[float], delay: int, label: str) -> dict:
    """Require a finite, audible, source-corresponding wet response after PDC."""
    frames = len(dry) // 2
    if len(output) != len(dry) or type(delay) is not int or not 0 <= delay < frames:
        raise ValueError(f"invalid {label} dry reference")
    dry_peak = output_peak = corresponding_peak = effect_peak = 0.0
    for frame in range(delay, frames):
        dry_frame = frame - delay
        for channel in (0, 1):
            reference = dry[2 * dry_frame + channel]
            actual = output[2 * frame + channel]
            dry_abs = abs(reference)
            output_abs = abs(actual)
            dry_peak = max(dry_peak, dry_abs)
            output_peak = max(output_peak, output_abs)
            if dry_abs >= PARITY_LIMIT:
                corresponding_peak = max(corresponding_peak, output_abs)
                # A delayed bypass plus an unrelated tail impulse has signal
                # energy and a nonzero difference, but never at the same
                # excited sample. Measure both on this channel and frame.
                if output_abs >= PARITY_LIMIT:
                    effect_peak = max(effect_peak, abs(actual - reference))
    if dry_peak < PARITY_LIMIT:
        raise ValueError(f"unresolvable dry signal energy in {label}")
    if output_peak < PARITY_LIMIT or corresponding_peak < PARITY_LIMIT:
        raise ValueError(f"silent or unresolvable, non-corresponding signal in {label}")
    if effect_peak < PARITY_LIMIT:
        raise ValueError(f"no identifiable wet effect in {label}")
    return dict(dry_peak=dry_peak, output_peak=output_peak,
                corresponding_peak=corresponding_peak, wet_effect_peak=effect_peak,
                delay_frames=delay, floor_dbfs=DBFS_LIMIT)


def require_distinct_excited_frames(lanes: list[list[float]], dry: list[float], latency: int) -> None:
    """Also check exact copies shorter than a rank window on the driven signal."""
    # The Walsh phase belongs to the source, even at converted rates.
    scales = [tuple(lane_scale(i, phase, 4) for i in range(4)) for phase in range(4)]
    previous = {}
    for frame in range(len(dry) // 2 - latency):
        left, right = dry[2 * frame], dry[2 * frame + 1]
        if abs((left + right) * .5) <= PARITY_LIMIT:
            previous.clear()
            continue
        start = 2 * (frame + latency)
        values = [(lane[start], lane[start + 1]) for lane in lanes]
        count = len(set(values))
        if count == 4:
            previous.clear()
            continue

        # Match the Float32 lane inputs and Processor::gateInput fold-down.
        drive = [float32((float32(left * gain) + float32(right * gain)) * .5)
                 for gain in scales[frame % 4]]

        # Count continuous exact stereo matches separately from evidence
        # that this pair was driven differently. A weak phase can occur
        # between resolved ones. Allow one crossing for a pair, but no
        # shared signal across all four when any pair is distinguishable.
        current = {}
        for i, j in itertools.combinations(range(4), 2):
            if values[i] != values[j] or max(map(abs, values[i])) < PARITY_LIMIT:
                continue
            run, resolved = previous.get((i, j), (0, 0))
            run += 1
            if abs(drive[i] - drive[j]) > PARITY_LIMIT:
                if count == 1:
                    raise ValueError("not independent: identical excited frame in all four output lanes")
                resolved += 1
            if run >= 4 and resolved >= 2:
                raise ValueError("not independent: copied output lanes across a full Walsh cycle")
            current[i, j] = run, resolved
        previous = current


def require_independent_outputs(lanes: list[list[float]], latency: int) -> None:
    """Reject four-lane output dependence with bounded, scaled elimination."""
    if len(lanes) != 4 or any(len(lane) != len(lanes[0]) for lane in lanes):
        raise ValueError("invalid four-lane output shape")
    # Cover the entire capture, with half-window overlap so a sustained
    # collapse straddling a boundary cannot hide behind independent rows.
    # Retain only the overlap and check any shorter tail as well.
    rows = []
    for index, row in enumerate(zip(*lanes)):
        # A resampled model can emit common bias before any modulated
        # input is observable. Compare every such sample for parity.
        # Begin rank testing at the first distinguishable row, never
        # later than the independently computed host latency. Overlap
        # keeps rows nonempty once testing starts, even across silence.
        if not rows and index < 2 * latency and max(row) - min(row) < PARITY_LIMIT:
            continue
        scale = max(map(abs, row))
        if scale < PARITY_LIMIT:
            continue
        rows.append([value / scale for value in row])
        if len(rows) == RANK_WINDOW:
            # Elimination consumes its argument. Keep intact overlap rows.
            require_independent_window([values.copy() for values in rows])
            rows = rows[RANK_WINDOW // 2:]
    # An exact window multiple still leaves a meaningful half-window.
    require_independent_window(rows)


def require_independent_window(rows: list[list[float]]) -> None:
    if len(rows) < 4:
        raise ValueError("insufficient resolvable signal for independent output lanes")

    rank = 0
    for column in range(4):
        pivot = max(range(rank, len(rows)), key=lambda index: abs(rows[index][column]))
        pivot_value = rows[pivot][column]
        if abs(pivot_value) < PARITY_LIMIT:
            continue
        rows[rank], rows[pivot] = rows[pivot], rows[rank]
        pivot_value = rows[rank][column]
        for index in range(rank + 1, len(rows)):
            factor = rows[index][column] / pivot_value
            if abs(factor) < PARITY_LIMIT:
                continue
            for trailing in range(column, 4):
                rows[index][trailing] -= factor * rows[rank][trailing]
        rank += 1
    if rank != 4:
        raise ValueError("GPU output lanes are not independent")


def startup_silence_frames(rate: int) -> int:
    if rate == MODEL_RATE:
        return STAGE_DELAY
    # ChainRate uses Lanczos A=12. ResamplingContainer::Reset pushes
    # GetNumSamplesRequiredFor(1) silent samples into the return converter
    # before Processor's 512 delayed model frames. ReadSamples at host f
    # reaches at most floor(f * MODEL_RATE / rate) + A - 1. The input FIR
    # at 96 kHz and the round-trip peak latency don't extend this guarantee.
    radius = 12
    prefill = radius + 2 + MODEL_RATE // rate
    first_center = prefill + STAGE_DELAY - (radius - 1)
    return (first_center * rate + MODEL_RATE - 1) // MODEL_RATE


def compare_audio(cpu: list[float], gpu: list[float], shift: int, total: int, rate: int) -> dict:
    # A matched pre-converter delay keeps the entire filter response in
    # both captures. With a raw CPU reference only verified zero padding
    # may fall beyond the GPU capture. Check the GPU prefix against zero.
    offset = 2 * shift
    if offset and any(cpu[-offset:]):
        raise ValueError("uncompared CPU tail requires a matched delayed reference")
    prefix = 2 * startup_silence_frames(rate)
    if any(gpu[:prefix]) or any(cpu[:prefix - offset]):
        raise ValueError("nonzero startup padding")
    peaks = [0.0, 0.0]
    squared = 0.0
    for channel in (0, 1):
        if (not any(cpu[2 * total - offset + channel:len(cpu) - offset:2]) or
                not any(gpu[2 * total + channel::2])):
            raise ValueError("silent comparison channel")
    for i, actual in enumerate(gpu):
        error = abs(actual - (cpu[i - offset] if i >= offset else 0.0))
        peaks[i % 2] = max(peaks[i % 2], error)
        squared += error * error

    def dbfs(value):
        return 20 * math.log10(value) if value else None

    peak = max(peaks)
    if peak > PARITY_LIMIT:
        raise ValueError(f"full-tail per-channel parity exceeds {DBFS_LIMIT} dBFS: {peaks}")
    return dict(frames_compared=len(gpu) // 2, alignment_frames=shift, exact_match=peak == 0,
                aligned_pair_frames=len(gpu) // 2 - shift, cpu_suffix_padding_frames=shift,
                peak_residual_dbfs=dbfs(peak), channel_peak_residual_dbfs=list(map(dbfs, peaks)),
                rms_residual=math.sqrt(squared / len(gpu)), limit_dbfs=DBFS_LIMIT)


def assign_lanes(cpu_lanes: list[list[float]], gpu_lanes: list[list[float]], shift: int,
                 total: int, rate: int) -> tuple[tuple[int, ...], dict[tuple[int, int], dict]]:
    """Require exactly one perfect matching under the permitted residual."""
    if len(cpu_lanes) != len(gpu_lanes):
        raise ValueError("CPU/GPU lane count mismatch")
    matrix = {}
    first_error = None
    for cpu_index, cpu in enumerate(cpu_lanes):
        for gpu_index, gpu in enumerate(gpu_lanes):
            try:
                matrix[cpu_index, gpu_index] = compare_audio(cpu, gpu, shift, total, rate)
            except ValueError as error:
                if first_error is None:
                    first_error = error
    assignments = [assignment for assignment in itertools.permutations(range(len(gpu_lanes)))
                   if all((cpu_index, gpu_index) in matrix
                          for cpu_index, gpu_index in enumerate(assignment))]
    if not assignments and first_error is not None:
        raise first_error
    if len(assignments) != 1:
        raise ValueError(f"ambiguous lane assignment at permitted residual: {len(assignments)} matches")
    return assignments[0], matrix


def validate(*, log: Path, cpu_log: Path, input_wav: Path, cpu_controls: list[Path],
             cpu_control_logs: list[Path], expected_child_index: int,
             cpu_outputs: list[Path], gpu_outputs: list[Path], model: Path,
             renderer: Path, rate: int, block: int, instances: int, tier: str,
             latency: int, expected_stages: int, expected_blocks: int,
             timing: Path, deadline: Path, manifest: Path, manifest_sha256: str,
             serialized_model: Path, expected_record_sha256: str, alignment: Optional[int] = None,
             cpu_timing: Optional[Path] = None, cpu_deadline: Optional[Path] = None) -> dict:
    if (any(type(v) is not int for v in (rate, block, instances, latency, expected_stages, expected_blocks))
            or rate not in CONVERSION or block not in (32, 64, 128) or instances not in (1, 4)
            or tier not in ("Lite", "Full") or expected_stages != ACTIVE_A2_STAGES_PER_LANE):
        raise ValueError("invalid A2 cell or exactly one active A2 stage per lane is required")
    if type(expected_child_index) is not int or expected_child_index < 0:
        raise ValueError("expected child index must be a nonnegative integer")
    if any(len(paths) != instances for paths in (cpu_outputs, gpu_outputs, cpu_controls, cpu_control_logs)):
        raise ValueError("one CPU, GPU, isolated CPU control and control log required per lane")
    if any(path is None for path in (manifest, serialized_model, timing, deadline, input_wav, cpu_log)):
        raise ValueError("manifest, serialized model, timing, deadline, stimulus and CPU log required")
    if (cpu_timing is None) != (cpu_deadline is None):
        raise ValueError("paced CPU timing and deadline must be supplied together")
    evidence = Evidence()
    cell = dict(rate=rate, block=block, instances=instances, tier=tier, gpu_stages=expected_stages,
                selected_child_index=expected_child_index)
    approved = approved_manifest(evidence.read("admission_manifest", manifest, manifest_sha256),
                                 cell, cpu_timing is not None)
    frames = approved["frames"]
    chain = STAGE_DELAY * expected_stages
    added = (chain * rate + MODEL_RATE // 2) // MODEL_RATE
    total = CONVERSION[rate] + added
    if latency != total:
        raise ValueError(f"expected total latency {total}, including {added} GPU samples")
    reference = approved["cpu_reference_chain_delay"]
    if reference != chain and (reference != 0 or rate != MODEL_RATE):
        raise ValueError("expected matched CPU chain delay (raw CPU allowed only at 48 kHz)")
    shift = 0 if reference == chain else added
    if alignment is not None and (type(alignment) is not int or alignment != shift):
        raise ValueError(f"alignment disagrees with verified delays, expected {shift}")
    # A2Host stops delivery on any partial host callback. Require at least
    # one model quantum of comparable audio after the complete latency.
    if frames % block or (frames - total) * MODEL_RATE < QUANTUM * rate:
        raise ValueError("partial callback or insufficient comparison interval")
    quanta = model_quanta(frames, rate, block)
    due = (quanta - LEAD) * expected_stages
    if due <= 0 or expected_blocks != due:
        raise ValueError(f"expected {due} delivered blocks per instance")

    pins = approved["sha256"]
    evidence.read("renderer", renderer, pins["renderer"], digest_only=True)
    model_bytes = evidence.read("model", model, pins["model"], byte_limit=MAX_NAM_BYTES)
    serialized_bytes = evidence.read("serialized_model", serialized_model, pins["serialized_model"], byte_limit=MAX_NAM_BYTES)
    if model_bytes != serialized_bytes:
        raise ValueError("source model bytes differ from serialized model bytes")
    identity = selected_model_identity(serialized_bytes, expected_sha256=pins["serialized_model"],
                                       expected_child_index=expected_child_index, expected_tier=tier)
    record = manifest.parent / approved["rows"][0]["record_filename"]
    if not 0 < regular(record, "record").stat().st_size <= CALIBRATION_MAX_BYTES:
        raise ValueError("invalid calibration record size")
    calibration = parse_calibration_record(evidence.read("record", record, pins["record"]),
                                           approved, tier, rate, block, instances)
    check_hash(expected_record_sha256)
    if pins["record"] != expected_record_sha256:
        raise ValueError("capture disagrees with independent record approval")

    logs = {}
    for key, path in (("log", log), ("cpu_log", cpu_log)):
        logs[key] = parse_log(evidence.read(key, path, pins[key]), approved, gpu=key == "log",
                              total=total, added=added, submitted=quanta * expected_stages, due=due,
                              role="admission" if key == "log" else "reference",
                              trace_required=key == "log" or cpu_timing is not None)

    def measured_timing(prefix, durations, deadlines):
        key, sidecar = prefix + "timing", prefix + "deadline"
        timing_bytes = evidence.read(key, durations, pins[key])
        deadline_bytes = evidence.read(sidecar, deadlines, pins[sidecar])
        measured = parse_timing(timing_bytes, deadline_bytes, rate, frames, block)
        if measured["max_callback_start_delay_ns"] != logs[prefix + "log"]["deadline"]["start"]:
            raise ValueError(f"{key} maximum callback start delay disagrees with deadline telemetry")
        trace = logs[prefix + "log"]["trace"]
        if (trace["count"] != measured["callback_count"] or
                trace["timing"] != hashlib.sha256(timing_bytes).hexdigest() or
                trace["deadline"] != hashlib.sha256(deadline_bytes).hexdigest()):
            raise ValueError(f"{key} and deadline trace digests disagree with renderer output")
        return measured

    measured = measured_timing("", timing, deadline)
    if cpu_timing is not None:
        logs["cpu_log"]["timing"] = measured_timing("cpu_", cpu_timing, cpu_deadline)

    stimulus = evidence.read("input", input_wav, pins["input"])
    values = samples(stimulus, rate, frames)
    if not any(values) or any(values[-2 * total:]):
        raise ValueError("silent input or insufficient input tail padding")
    if instances == 4:
        require_full_rank_excitation(values)
    if len(logs["cpu_log"]["control"]) != instances:
        raise ValueError("missing CPU reference control identities")
    cpu_lanes, gpu_lanes = [], []
    control_results = []
    buffer_events = []
    wet_results = []
    cpu_delay = CONVERSION[rate] + (reference * rate + MODEL_RATE // 2) // MODEL_RATE
    for i, row in enumerate(approved["rows"]):
        # Bind every event to the renderer's exact Float32 lane stream.
        gain = float32(1 - i / (2 * instances))
        scaled = lane_input_values(values, i, instances)
        expected_input_sha = payload_sha256(scaled)
        if expected_input_sha != row["control_input_sha256"]:
            raise ValueError(f"incorrect isolated control stimulus for lane {i}")
        control_log = evidence.read(f"control_log_{i}", cpu_control_logs[i], row["control_log_sha256"])
        control = parse_log(control_log, approved, gpu=False, isolated=True, total=total,
                            added=added, submitted=quanta * expected_stages, due=due,
                            role="isolated", trace_required=False)
        isolated_event = control["control"][0]
        if isolated_event["input_sha"] != expected_input_sha:
            raise ValueError(f"isolated control input identity disagrees for lane {i}")
        control_data = evidence.read(f"control_{i}", cpu_controls[i], row["control_sha256"])
        control_values = samples(control_data, rate, frames)
        control_output_sha = payload_sha256(control_values)
        cpu_data = evidence.read(f"cpu_{i}", cpu_outputs[i], row["cpu_sha256"])
        cpu_values = samples(cpu_data, rate, frames)
        cpu_output_sha = payload_sha256(cpu_values)
        reference_event = logs["cpu_log"]["control"][i]
        gpu_data = evidence.read(f"gpu_{i}", gpu_outputs[i], row["gpu_sha256"])
        gpu_values = samples(gpu_data, rate, frames)
        gpu_output_sha = payload_sha256(gpu_values)
        admission_event = logs["log"]["admission"][i]
        wet_results.append(dict(
            cpu=require_wet_effect(cpu_values, scaled, cpu_delay, f"CPU lane {i}"),
            control=require_wet_effect(control_values, scaled, cpu_delay, f"isolated lane {i}"),
            gpu=require_wet_effect(gpu_values, scaled, total, f"GPU lane {i}")))
        cpu_lanes.append(cpu_values)
        gpu_lanes.append(gpu_values)
        control_results.append((i, gain, row, control))
        buffer_events.append((isolated_event, reference_event, admission_event, control_values,
                              control_output_sha, cpu_values, cpu_output_sha, gpu_output_sha,
                              expected_input_sha))

    assignment, pair_results = assign_lanes(cpu_lanes, gpu_lanes, shift, total, rate)
    reject_neighboring_mix(cpu_lanes, gpu_lanes, shift, total, rate)
    if instances == 4:
        require_independent_outputs(gpu_lanes, total)
        require_distinct_excited_frames(gpu_lanes, values, total)
    if assignment != tuple(range(instances)):
        raise ValueError("GPU lane assignment disagrees with CPU/control lane order")
    for i, (isolated_event, reference_event, admission_event, control_values, control_output_sha,
            cpu_values, cpu_output_sha, gpu_output_sha, expected_input_sha) in enumerate(buffer_events):
        row = approved["rows"][i]
        if control_values != cpu_values:
            raise ValueError(f"isolated control does not reproduce CPU lane {i}")
        if control_output_sha != row["control_output_sha256"]:
            raise ValueError(f"isolated control output identity disagrees for lane {i}")
        if (isolated_event["output_sha"] != control_output_sha or
                reference_event["input_sha"] != expected_input_sha or
                reference_event["output_sha"] != cpu_output_sha or
                admission_event["input_sha"] != expected_input_sha or
                admission_event["output_sha"] != gpu_output_sha):
            raise ValueError(f"renderer buffer identity disagrees for lane {i}")
    audio = []
    for cpu_index, gpu_index in enumerate(assignment):
        i, gain, row, control = control_results[cpu_index]
        audio.append(dict(pair_results[cpu_index, gpu_index], index=i, gpu_index=gpu_index, gain=gain,
                          control_input_sha256=row["control_input_sha256"],
                          control_output_sha256=row["control_output_sha256"],
                          control_selection=control["control"][0], wet_effect=wet_results[i]))
    return {
        "kind": "tone3000-a2-active-admission-offline",
        "claims": {"active_a2_delivery": True, "a2_realtime_support": False,
                   "live_host_verification": False, "public_release_qualification": False},
        "fixture": dict(rate_hz=rate, block_frames=block, frames=frames, instances=instances,
                        tier=tier, selected_child_index=expected_child_index,
                        latency_samples=total, added_latency_samples=added,
                        cpu_reference_chain_delay=reference, gpu_stages=expected_stages,
                        model_quanta_per_stage=quanta, gpu_blocks_per_instance=due),
        "model_identity": dict(model_id=identity.model_id, raw_child_sha256=identity.raw_child_sha256,
                               fingerprint_sha256=identity.fingerprint_sha256),
        "provenance": evidence.provenance,
        "calibration": calibration,
        "delivery": logs["log"],
        "cpu_reference": logs["cpu_log"],
        "audio": audio,
        "timing": measured,
    }


class StoreOnce(argparse.Action):
    def __call__(self, parser, namespace, values, option_string=None):
        if getattr(namespace, self.dest, None) is not None:
            raise argparse.ArgumentError(self, "duplicate option")
        setattr(namespace, self.dest, values)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter,
                                     allow_abbrev=False)
    # Handle both --name value and --name=value after argparse resolves the
    # destination. Lane arguments already take their full list in one use.
    parser.register("action", None, StoreOnce)
    for name in ("log", "cpu-log", "input-wav", "model", "renderer", "manifest",
                 "serialized-model", "timing", "deadline", "report"):
        parser.add_argument(f"--{name}", type=Path, required=True)
    for name in ("cpu-output", "gpu-output", "cpu-control", "cpu-control-log"):
        parser.add_argument(f"--{name}", dest=name.replace("-", "_") + "s", type=Path, nargs="+", required=True)
    parser.add_argument("--cpu-timing", type=Path)
    parser.add_argument("--cpu-deadline", type=Path)
    parser.add_argument("--rate", type=int, required=True, choices=tuple(CONVERSION))
    parser.add_argument("--block", type=int, required=True, choices=(32, 64, 128))
    parser.add_argument("--instances", type=int, required=True, choices=(1, 4))
    parser.add_argument("--tier", required=True, choices=("Lite", "Full"))
    parser.add_argument("--expected-child-index", type=int, required=True,
                        help="independently expected zero-based child in the serialized model")
    parser.add_argument("--latency-samples", dest="latency", type=int, required=True)
    parser.add_argument("--gpu-stages", dest="expected_stages", type=int, required=True)
    parser.add_argument("--gpu-blocks-per-instance", dest="expected_blocks", type=int, required=True)
    parser.add_argument("--manifest-sha256", required=True, help="SHA-256 from independent approval")
    parser.add_argument("--expected-record-sha256", required=True,
                        help="exact calibration record hash from the independently approved package handoff")
    parser.add_argument("--alignment-frames", dest="alignment", type=int, help="assert the derived alignment")
    args = vars(parser.parse_args())
    report_path = args.pop("report")
    try:
        report = validate(**args)
        payload = json.dumps(report, indent=2, sort_keys=True, allow_nan=False)
        with report_path.open("x", encoding="utf-8") as output:
            output.write(payload + "\n")
        print(f"PASS active A2 {args['tier']} {args['rate']}Hz/{args['block']}f/{args['instances']}inst")
        return 0
    except (OSError, ValueError, RecursionError) as error:
        print(f"HOLD {error}")
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
