"""Verify a pinned TONE3000 v0.0.5 worker review using collected bytes only.

The caller independently authenticates the pins, producer, reviewer, provider
build and worker binary, and replays the raw logs against the manifest. These
checks cover the manifest, timing and calibration content. They cannot prove
that a physical device ran a trial or grant product admission.
"""

from __future__ import annotations

import hashlib
from itertools import chain, product
import re
from typing import Any
import unicodedata

from a2_measured_timing import (
    LEAD_BLOCKS, _BUILD_ID, _boolean, _digest, _has_selectable_timing_pair,
    _integer, _keys, _load_json, _text, _validated_approvals,
)

_WORKER_SCHEMA = "tone3000.a2-worker-manifest.v1"
_REVIEW_SCHEMA = "tone3000.a2-worker-review.v1"
_RELEASE = "0.0.5"
# Each reviewed target is one (hardware model, macOS build) with its GPU
# identity. The M3 target stays the default. A caller selects another reviewed
# target explicitly; a manifest, record or review can never select it. Keep
# imports pure and check these stamps against the publication policy in the
# test suite.
_TARGET = ("Mac15,14", "26C91")
_GPU = ("Apple M3 Ultra", 0x106B, 0)
_APPROVED_TARGETS = {
    _TARGET: _GPU,
    ("Mac17,7", "26C62"): ("Apple M5 Max", 0x106B, 0),
}
_SDK_STAMPS = ("1.333.0", "ea830d94af0ac49c5d88d86804153b318785a8be",
               "34b40be8613254ef6e726db2c1f856707f9fbfb5")
_REVISION = re.compile(r"[a-f0-9]{40}")
_RATES = (44_100, 48_000, 96_000)
_BLOCKS = (32, 64, 128)
_LANES = (1, 4)
_MODEL_QUANTUM_FRAMES = 128
_REQUIRED_WINDOWS = frozenset(product(_RATES, _BLOCKS))
_REQUIRED_CELLS = (frozenset((rate, block, 4) for rate, block in _REQUIRED_WINDOWS)
                   | frozenset((rate, 128, 1) for rate in _RATES))

_DIAGNOSTIC_FIELDS = (
    "deadline_misses",
    "dropouts",
    "fallback_blocks",
    "protected_cpu_blocks",
    "schedule_overruns",
    "callback_overruns",
    "worker_rejections",
    "pair_errors",
)


def _nonzero_digest(value: Any, label: str) -> str:
    digest = _digest(value, label)
    if digest == "0" * 64:
        raise ValueError(f"{label} must be nonzero")
    return digest


def _identity(value: Any, label: str) -> str:
    text = _text(value, label)
    if not text.isprintable() or text.strip() != text:
        raise ValueError(f"invalid {label}")
    return " ".join(unicodedata.normalize("NFKC", text).casefold().split())


def _ceil_div(numerator: int, denominator: int) -> int:
    return (numerator + denominator - 1) // denominator


def _expected_model_samples(rate: int, block: int, outer_callbacks: int) -> int:
    cumulative_frames = block * outer_callbacks
    if rate == 44_100:
        # 48 kHz / 44.1 kHz = 160 / 147, with the native 35-tick initial phase.
        callback_bound = outer_callbacks * _ceil_div(block * 160, 147)
        phase_bound = _ceil_div(cumulative_frames * 160 + 35, 147)
        return min(callback_bound, phase_bound)
    return cumulative_frames * 48_000 // rate


def _plan() -> list[dict[str, Any]]:
    """Mirror the nominal counts and priority order in A2WorkerTrialPlan.hpp."""
    first = (("lite", 44_100, 64, 4), ("lite", 44_100, 128, 4), ("lite", 96_000, 32, 4))
    cells = product(("lite", "full"), _RATES, _BLOCKS, _LANES)
    result = []
    for tier, rate, block, lanes in chain(first, (cell for cell in cells if cell not in first)):
        priority = (tier, rate, block, lanes) in first
        seconds = 180 if priority else 15 if lanes == 1 else 60
        callbacks = _ceil_div(rate * seconds, block)
        frames = callbacks * block
        samples = _expected_model_samples(rate, block, callbacks)
        quanta = samples // _MODEL_QUANTUM_FRAMES
        result.append({
            "tier": tier,
            "sample_rate": rate,
            "block_frames": block,
            "lanes": lanes,
            "measurement_seconds": seconds,
            "priority": priority,
            "outer_callbacks": callbacks,
            "cumulative_outer_frames": frames,
            "nominal_timer_offset_ns": frames * 1_000_000_000 // rate,
            "expected_model_samples": samples,
            "expected_model_quanta_per_lane": quanta,
            "expected_model_quanta_all_lanes": quanta * lanes,
        })
    return result


_PLAN = _plan()
_Shape = tuple[str, int, int, int]


def _validate_trials(trials: Any, pins: dict[str, str]) -> tuple[dict[_Shape, int], int]:
    if type(trials) is not list or len(trials) != len(_PLAN):
        raise ValueError("worker manifest must contain exactly 36 trials")
    gaps = {}
    logs = set()
    global_max = 0
    for index, (trial, expected) in enumerate(zip(trials, _PLAN)):
        label = f"worker manifest.trials[{index}]"
        _keys(trial, set(expected) | {"raw_log_sha256", "calibration_sha256",
                                     "diagnostics", "lane_measurements"}, label)
        # Exact types matter here. JSON true and 1.0 compare equal to 1.
        for field, value in expected.items():
            if type(trial[field]) is not type(value) or trial[field] != value:
                raise ValueError(f"{label}.{field} does not match the ordered trial plan")
        log = _nonzero_digest(trial["raw_log_sha256"], f"{label}.raw_log_sha256")
        if log in logs:
            raise ValueError(f"{label} reuses another trial's raw log")
        logs.add(log)
        if trial["calibration_sha256"] != pins[trial["tier"]]:
            raise ValueError(f"{label} does not bind the expected calibration")
        diagnostics = _keys(trial["diagnostics"], set(_DIAGNOSTIC_FIELDS), f"{label}.diagnostics")
        for name, count in diagnostics.items():
            if _integer(count, f"{label}.{name}") != 0:
                raise ValueError(f"{label} contains a nonzero diagnostic: {name}")

        lanes = trial["lane_measurements"]
        if type(lanes) is not list or len(lanes) != expected["lanes"]:
            raise ValueError(f"{label} has the wrong lane count")
        lane_gaps = []
        for lane_index, lane in enumerate(lanes):
            tag = f"{label}.lane_measurements[{lane_index}]"
            _keys(lane, {"submission_count", "max_worker_submission_ns", "shortest_outer_gap_ns"}, tag)
            count = _integer(lane["submission_count"], f"{tag}.submission_count")
            if count != expected["expected_model_quanta_per_lane"]:
                raise ValueError(f"{tag} submission count does not match nominal quanta")
            maximum = _integer(lane["max_worker_submission_ns"], f"{tag}.max_worker_submission_ns", positive=True)
            global_max = max(global_max, maximum)
            lane_gaps.append(_integer(lane["shortest_outer_gap_ns"], f"{tag}.shortest_outer_gap_ns", positive=True))
        shape = trial["tier"], trial["sample_rate"], trial["block_frames"], trial["lanes"]
        gaps[shape] = min(lane_gaps)
    return gaps, _ceil_div(global_max * 120, 100)


def _require_tier_coverage(filename: str, cells: list[dict[str, Any]], rows: list[dict[str, Any]]) -> None:
    """Require a complete, measured release matrix even if the generator evolves."""
    cell_keys = {(c["host_sample_rate"], c["host_block_size"], c["instances"]) for c in cells}
    if len(cells) != len(_REQUIRED_CELLS) or cell_keys != _REQUIRED_CELLS:
        raise ValueError(f"{filename} requires 9 four-stream cells and 3 single-stream baselines")
    if not all(cell["passed"] is True for cell in cells):
        raise ValueError(f"{filename} has a failed calibration cell")
    windows = {(row["sample_rate"], row["block_frames"]) for row in rows}
    if len(rows) != len(_REQUIRED_WINDOWS) or windows != _REQUIRED_WINDOWS:
        raise ValueError(f"{filename} requires 9 unique timing windows")
    for row in rows:
        _keys(row, {"sample_rate", "block_frames", "single", "four"}, f"{filename} measured timing")


def _approved_target(value: Any) -> tuple[tuple[str, str], tuple[str, int, int]]:
    """Return the exact reviewed target and its GPU, or raise ValueError."""
    if (type(value) is not tuple or len(value) != 2
            or any(type(part) is not str for part in value)):
        raise ValueError("expected_target must be a (hardware model, macOS build) tuple of two strings")
    if value not in _APPROVED_TARGETS:
        raise ValueError("expected_target is not a reviewed v0.0.5 target")
    return value, _APPROVED_TARGETS[value]


def _verify_measurements(worker: dict[str, Any], timing: bytes, records: dict[str, bytes],
                         target: tuple[str, str], expected_gpu: tuple[str, int, int]) -> tuple[int, int]:
    machine = _keys(worker["machine"], {"hardware_model", "macos_build"}, "worker machine")
    if (machine["hardware_model"], machine["macos_build"]) != target:
        raise ValueError("worker machine differs from the expected v0.0.5 target")
    names = {f"{target[0]}-{target[1]}-{tier}.json" for tier in ("lite", "full")}
    if type(records) is not dict or set(records) != names:
        raise ValueError("expected the canonical Lite and Full calibration files of the expected target")

    sdk = _keys(worker["sdk"], {"version", "provider_build", "source_revision", "lead_blocks"}, "worker SDK")
    if (sdk["version"], sdk["source_revision"]) != _SDK_STAMPS[:2]:
        raise ValueError("worker SDK does not match the v0.0.5 release")
    if _integer(sdk["lead_blocks"], "worker lead_blocks") != LEAD_BLOCKS:
        raise ValueError("worker lead does not match the runtime")
    provider = _text(sdk["provider_build"], "worker provider_build", pattern=_BUILD_ID)
    binary = _keys(worker["worker"], {"executable_sha256", "source_revision"}, "worker identity")
    _nonzero_digest(binary["executable_sha256"], "worker executable_sha256")
    if _text(binary["source_revision"], "worker source_revision", pattern=_REVISION) == "0" * 40:
        raise ValueError("worker source revision must be nonzero")

    # Use the generator's strict JSON and histogram checks, matching GPU
    # identity across tiers while allowing a restart and tier-specific programs.
    validated, entries, pins = _validated_approvals(timing, records, sdk["version"], provider)
    by_tier = {tier: pins[name] for name, (tier, _) in entries.items()}
    gaps, allowance = _validate_trials(worker["trials"], by_tier)
    for filename, (tier, rows) in entries.items():
        record = validated[filename]
        gpu = record["gpu"]
        if (gpu["name"], gpu["vendor_id"], gpu["device_id"]) != expected_gpu:
            raise ValueError(f"{filename} does not identify the expected {expected_gpu[0]}")
        stamps = record["sdk"]
        if (stamps["revision"], stamps["dawn_revision"]) != _SDK_STAMPS[1:]:
            raise ValueError(f"{filename} has unapproved Pulp or Dawn stamps")
        # The generator validates complete keys but permits failed cells and
        # worker exclusions. This release needs measured pairs at every key.
        _require_tier_coverage(filename, record["cells"], rows)
        for row in rows:
            rate, block = row["sample_rate"], row["block_frames"]
            if not _has_selectable_timing_pair(record, [row]):
                raise ValueError(f"{filename} has no usable window for {rate}/{block}")
            for key, lanes in (("single", 1), ("four", 4)):
                if row[key]["submission_allowance_ns"] != allowance:
                    raise ValueError(f"{filename} allowance differs from the global maximum plus 20%")
                if row[key]["shortest_outer_gap_ns"] != gaps[tier, rate, block, lanes]:
                    raise ValueError(f"{filename} has an incorrect {key} gap for {rate}/{block}")
    return len(gaps), allowance


def verify_worker_review(
    worker_bytes: bytes,
    review_bytes: bytes,
    timing_bytes: bytes,
    records: dict[str, bytes],
    *,
    expected_worker_sha256: str,
    expected_review_sha256: str,
    expected_timing_sha256: str,
    expected_target: tuple[str, str] = _TARGET,
) -> dict[str, Any]:
    """Return bound observations or raise ValueError for an incomplete review.

    expected_target selects one reviewed (hardware model, macOS build) from the
    caller's independently approved input. It defaults to the historical M3
    target and never comes from the reviewed bytes.
    """
    target, expected_gpu = _approved_target(expected_target)
    for label, raw, pin in (
        ("worker manifest", worker_bytes, expected_worker_sha256),
        ("review receipt", review_bytes, expected_review_sha256),
        ("timing input", timing_bytes, expected_timing_sha256),
    ):
        if type(raw) is not bytes or hashlib.sha256(raw).hexdigest() != _nonzero_digest(pin, label):
            raise ValueError(f"{label} does not match its independent pin")

    worker = _keys(_load_json(worker_bytes, "worker manifest"),
                   {"schema", "release", "producer", "machine", "sdk", "worker", "trials"}, "worker")
    review = _keys(_load_json(review_bytes, "review receipt"),
                   {"schema", "release", "reviewer", "independent", "verdict",
                    "worker_manifest_sha256", "timing_input_sha256"}, "review")
    if worker["schema"] != _WORKER_SCHEMA or worker["release"] != _RELEASE:
        raise ValueError("wrong worker schema or release")
    if review["schema"] != _REVIEW_SCHEMA or review["release"] != _RELEASE:
        raise ValueError("wrong review schema or release")
    if (review["worker_manifest_sha256"] != expected_worker_sha256 or
            review["timing_input_sha256"] != expected_timing_sha256):
        raise ValueError("review does not bind the pinned manifest and timing input")
    _boolean(review["independent"], "review.independent", True)
    if review["verdict"] != "PASS":
        raise ValueError("worker review must have a PASS verdict")
    if _identity(review["reviewer"], "reviewer") == _identity(worker["producer"], "producer"):
        raise ValueError("the worker producer cannot review its own manifest")

    count, allowance = _verify_measurements(worker, timing_bytes, records, target, expected_gpu)
    return {
        "release": _RELEASE,
        "worker_sha256": expected_worker_sha256,
        "review_sha256": expected_review_sha256,
        "timing_sha256": expected_timing_sha256,
        "reviewer": review["reviewer"],
        "producer": worker["producer"],
        "hardware_model": target[0],
        "macos_build": target[1],
        "sdk_version": worker["sdk"]["version"],
        "lead_blocks": LEAD_BLOCKS,
        "trial_count": count,
        "record_names": tuple(sorted(records)),
        "common_submission_allowance_ns": allowance,
    }
