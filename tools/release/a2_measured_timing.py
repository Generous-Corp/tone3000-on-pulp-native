"""Generate the deterministic A2 measured-timing approval header.

The manifest is the authority for timing observations.  The record mapping is
the authority for the opaque calibration bytes, and every manifest digest must
match one of those bytes before any C++ is emitted.
"""

from __future__ import annotations

import datetime as _datetime
import hashlib
import json
import re
import struct
from typing import Any


_BUILD_ID = re.compile(r"[A-Za-z0-9][A-Za-z0-9._:+-]*$")
_FILENAME = re.compile(
    r"([A-Za-z]+[0-9]+,[0-9]+)-([0-9]+[A-Z][0-9]+[a-z]?)-(lite|full)\.json$"
)
_SHA256 = re.compile(r"[a-f0-9]{64}$")
_RATES = frozenset((44_100, 48_000, 96_000))
_BLOCKS = frozenset((32, 64, 128))
_FOUR_STREAM_CELLS = frozenset((rate, block, 4) for rate in _RATES for block in _BLOCKS)
_ONE_STREAM_CELLS = frozenset((rate, 128, 1) for rate in _RATES)
_EXPECTED_CELLS = _FOUR_STREAM_CELLS | _ONE_STREAM_CELLS
_EXPECTED_TIMINGS = frozenset((rate, block) for rate in _RATES for block in _BLOCKS)
_CALIBRATION_WARMUP = 375
# Reviewed GPU identity (name, vendor, device) for each reviewed target. A record
# for a reviewed target must carry it, whatever its filename and machine fields say.
REVIEWED_TARGET_GPUS = {
    ("Mac15,14", "26C91"): ("Apple M3 Ultra", 0x106B, 0),
    ("Mac17,7", "26C62"): ("Apple M5 Max", 0x106B, 0),
}
LEAD_BLOCKS = 5  # a2LeadBlocks in native/src/A2CallbackTiming.hpp
_CALIBRATION_QUANTA_PER_LANE = 112_500

LINK_MAGIC = b"T3K-A2-TIMING-LINK-v3"
LINK_MAGIC_SIZE = 32
LINK_IDENTITY_SIZE = 256
LINK_RECORD_NAME_SIZE = 128
LINK_HEADER = struct.Struct("<32sIIII")
LINK_RECORD_PREFIX = struct.Struct("<128s32s8s")
LINK_CELL = struct.Struct("<IIIIQQQB7x")
LINK_TIMING = struct.Struct("<IIQQQQ32s")


class _DuplicateKey(ValueError):
    pass


def _reject_duplicate_keys(items: list[tuple[str, Any]]) -> dict[str, Any]:
    result: dict[str, Any] = {}
    for key, value in items:
        if key in result:
            raise _DuplicateKey(f"duplicate JSON key: {key}")
        result[key] = value
    return result


def _reject_constant(value: str) -> None:
    raise ValueError(f"non-finite JSON value: {value}")


def _load_json(data: bytes, label: str) -> dict[str, Any]:
    if type(data) is not bytes:
        raise ValueError(f"{label} must be bytes")
    try:
        value = json.loads(
            data.decode("utf-8"),
            object_pairs_hook=_reject_duplicate_keys,
            parse_constant=_reject_constant,
        )
    except (UnicodeDecodeError, json.JSONDecodeError, _DuplicateKey, ValueError) as exc:
        raise ValueError(f"{label} is not strict UTF-8 JSON: {exc}") from exc
    if not isinstance(value, dict):
        raise ValueError(f"{label} root must be an object")
    return value


def _keys(value: Any, expected: set[str], label: str) -> dict[str, Any]:
    if not isinstance(value, dict) or set(value) != expected:
        raise ValueError(f"{label} must contain exactly {sorted(expected)}")
    return value


def _text(value: Any, label: str, *, pattern: re.Pattern[str] | None = None) -> str:
    if not isinstance(value, str) or not value or (pattern is not None and not pattern.fullmatch(value)):
        raise ValueError(f"{label} must be a canonical nonempty string")
    if len(value.encode("utf-8")) > 256 or "\0" in value:
        raise ValueError(f"{label} must fit the SDK limit of 256 UTF-8 bytes without NUL")
    return value


def _integer(value: Any, label: str, *, positive: bool = False) -> int:
    if isinstance(value, bool) or not isinstance(value, int) or value >= (1 << 63) or (value <= 0 if positive else value < 0):
        qualifier = "positive" if positive else "nonnegative"
        raise ValueError(f"{label} must be a {qualifier} integer")
    return value


def _boolean(value: Any, label: str, expected: bool) -> bool:
    if type(value) is not bool or value is not expected:
        raise ValueError(f"{label} must be {str(expected).lower()}")
    return value


def _filename(value: Any) -> tuple[str, str, str]:
    name = _text(value, "record filename")
    match = _FILENAME.fullmatch(name)
    if match is None:
        raise ValueError(f"record filename is not canonical: {name!r}")
    model, os_build, tier = match.groups()
    if len(model) >= 64 or len(os_build) >= 64:
        raise ValueError("record target name exceeds the SDK limit")
    return model, os_build, tier


def _digest(value: Any, label: str) -> str:
    return _text(value, label, pattern=_SHA256)


def _percentile(samples: list[list[int]], percent: int) -> int:
    total = sum(pair[1] for pair in samples)
    rank = (total * percent + 99) // 100
    seen = 0
    for micros, count in samples:
        seen += count
        if seen >= rank:
            return micros
    # A failed run can stop before the first successful delivery.
    return 0


def _measured_callbacks(rate: int, block: int, quanta: int) -> int:
    # Pulp counts callbacks with submissions, shared by all lanes. At
    # 44.1 kHz / 128, the first and last measured submissions can share
    # a callback with another quantum, including one from warmup.
    brought, needed = block * 48_000, rate * 128
    if brought <= needed:
        return quanta
    first = ((_CALIBRATION_WARMUP + 1) * needed - 1) // brought
    last = ((_CALIBRATION_WARMUP + quanta) * needed - 1) // brought
    return last - first + 1


def _failed_submission_window(rate: int, block: int, callbacks: int) -> tuple[int, int]:
    """Return the counted quanta per stream and the uncounted terminal capacity."""
    limit = _CALIBRATION_QUANTA_PER_LANE
    brought, needed = block * 48_000, rate * 128
    if brought <= needed:
        # Only callbacks that submit at least one measured quantum count.
        if callbacks > limit:
            raise ValueError("failed cell exceeds paced callback bounds")
        return callbacks, int(callbacks < limit)
    first = ((_CALIBRATION_WARMUP + 1) * needed - 1) // brought
    last = ((_CALIBRATION_WARMUP + limit) * needed - 1) // brought
    if callbacks > last - first + 1:
        raise ValueError("failed cell exceeds paced callback bounds")

    def after(count: int) -> int:
        return min(limit, (first + count) * brought // needed - _CALIBRATION_WARMUP) if count else 0

    measured = after(callbacks)
    return measured, after(callbacks + 1) - measured


def _check_failed_counts(rate: int, block: int, lanes: int, callbacks: int,
                         deliveries: int, missed: int, late: int, invalid: int) -> None:
    # All streams share one callback counter. The producer stops at its first
    # error and drains at most three outstanding submissions per stream.
    sent, terminal = _failed_submission_window(rate, block, callbacks)
    counted = sent * lanes
    slots = 3 * lanes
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


# Retain the signed-off inputs for provenance but emit no timing approval
# for this target. Both tiers missed delivery deadlines on quiet runs.
_EVIDENCE_ONLY = frozenset({"MacBookPro18,4-26C62-full.json", "MacBookPro18,4-26C62-lite.json"})


def _validate_timestamp(value: Any) -> None:
    timestamp = _text(value, "record measured_at")
    try:
        parsed = _datetime.datetime.fromisoformat(timestamp.replace("Z", "+00:00"))
    except ValueError as exc:
        raise ValueError("record measured_at must be ISO-8601") from exc
    if parsed.tzinfo is None:
        raise ValueError("record measured_at must include a timezone")


def _validate_record(raw: bytes, tier: str, filename: str) -> dict[str, Any]:
    if type(raw) is not bytes or not 0 < len(raw) <= 1 << 20:
        raise ValueError(f"record {filename} size exceeds the Pulp reader limit or is empty")
    value = _keys(
        _load_json(raw, f"record {filename}"),
        {"schema", "schema_version", "synthetic", "measured_at", "sdk", "machine", "gpu", "model", "cells"},
        f"record {filename}",
    )
    if _text(value["schema"], f"record {filename}.schema") != "pulp.gpu-a2-calibration":
        raise ValueError(f"record {filename} has the wrong schema")
    if _integer(value["schema_version"], f"record {filename}.schema_version") != 1:
        raise ValueError(f"record {filename} has the wrong schema version")
    _boolean(value["synthetic"], f"record {filename}.synthetic", False)
    _validate_timestamp(value["measured_at"])

    sdk = _keys(value["sdk"], {"revision", "modified", "dawn_revision", "a2_program_sha256"}, f"record {filename}.sdk")
    revision = _text(sdk["revision"], f"record {filename}.sdk.revision")
    if not re.fullmatch(r"[0-9a-f]{40}", revision) or set(revision) == {"0"}:
        raise ValueError(f"record {filename} has an invalid SDK revision")
    _boolean(sdk["modified"], f"record {filename}.sdk.modified", False)
    dawn_revision = _text(sdk["dawn_revision"], f"record {filename}.sdk.dawn_revision")
    if not re.fullmatch(r"[0-9a-f]{40}", dawn_revision) or set(dawn_revision) == {"0"}:
        raise ValueError(f"record {filename} has an invalid Dawn revision")
    if _digest(sdk["a2_program_sha256"], f"record {filename}.sdk.a2_program_sha256") == "0" * 64:
        raise ValueError(f"record {filename} has an empty program digest")

    machine = _keys(value["machine"], {"hardware_model", "macos_build"}, f"record {filename}.machine")
    _text(machine["hardware_model"], f"record {filename}.machine.hardware_model")
    _text(machine["macos_build"], f"record {filename}.machine.macos_build")
    expected_model, expected_os_build, _ = _filename(filename)
    if machine["hardware_model"] != expected_model or machine["macos_build"] != expected_os_build:
        raise ValueError(f"record {filename} machine identity does not match its canonical filename")

    gpu = _keys(
        value["gpu"],
        {"name", "vendor_id", "device_id", "native_device_id", "native_authenticated", "registry_id"},
        f"record {filename}.gpu",
    )
    _text(gpu["name"], f"record {filename}.gpu.name")
    vendor_id = _integer(gpu["vendor_id"], f"record {filename}.gpu.vendor_id")
    device_id = _integer(gpu["device_id"], f"record {filename}.gpu.device_id")
    native_device_id = _integer(gpu["native_device_id"], f"record {filename}.gpu.native_device_id")
    if vendor_id == 0 or vendor_id > 0xFFFFFFFF or device_id > 0xFFFFFFFF or native_device_id > 0xFFFFFFFF:
        raise ValueError(f"record {filename} has an invalid GPU identity")
    _boolean(gpu["native_authenticated"], f"record {filename}.gpu.native_authenticated", True)
    if native_device_id != device_id:
        raise ValueError(f"record {filename} has mismatched GPU device identities")
    _text(gpu["registry_id"], f"record {filename}.gpu.registry_id")
    reviewed_gpu = REVIEWED_TARGET_GPUS.get((expected_model, expected_os_build))
    if reviewed_gpu is not None and (gpu["name"], vendor_id, device_id) != reviewed_gpu:
        raise ValueError(f"record {filename} does not identify the reviewed target GPU {reviewed_gpu[0]}")

    model = _keys(value["model"], {"kind", "sample_rate", "block_size", "slots"}, f"record {filename}.model")
    if _text(model["kind"], f"record {filename}.model.kind") != tier:
        raise ValueError(f"record {filename} tier does not match its model identity")
    for name, expected in (("sample_rate", 48_000), ("block_size", 128), ("slots", 3)):
        if _integer(model[name], f"record {filename}.model.{name}") != expected:
            raise ValueError(f"record {filename} has a noncanonical model identity")

    cells = value["cells"]
    if not isinstance(cells, list) or len(cells) != 12:
        raise ValueError(f"record {filename} must contain exactly 12 cells")
    seen: set[tuple[int, int, int]] = set()
    passed_keys: set[tuple[int, int, int]] = set()
    for index, cell_value in enumerate(cells):
        cell = _keys(
            cell_value,
            {"host_sample_rate", "host_block_size", "instances", "paced_callbacks", "delivery_us", "summary", "missed", "late", "invalid", "passed"},
            f"record {filename}.cells[{index}]",
        )
        rate = _integer(cell["host_sample_rate"], f"record {filename}.cells[{index}].host_sample_rate")
        block = _integer(cell["host_block_size"], f"record {filename}.cells[{index}].host_block_size")
        instances = _integer(cell["instances"], f"record {filename}.cells[{index}].instances")
        key = (rate, block, instances)
        if key in seen or key not in _EXPECTED_CELLS:
            raise ValueError(f"record {filename} has a noncanonical cell key: {key}")
        seen.add(key)
        label = f"record {filename}.cells[{index}]"
        callbacks = _integer(cell["paced_callbacks"], f"{label}.paced_callbacks")
        missed, late, invalid = (
            _integer(cell[name], f"{label}.{name}") for name in ("missed", "late", "invalid")
        )
        has_errors = bool(missed or late or invalid)
        if has_errors and cell["passed"] is True:
            raise ValueError(f"{label} marks a failed cell as passed")
        _boolean(cell["passed"], f"{label}.passed", not has_errors)

        samples = cell["delivery_us"]
        if not isinstance(samples, list) or (not samples and cell["passed"]):
            raise ValueError(f"record {filename} has an empty delivery histogram")
        previous = 0
        total = 0
        normalized_samples: list[list[int]] = []
        for sample_index, sample in enumerate(samples):
            if not isinstance(sample, list) or len(sample) != 2:
                raise ValueError(f"record {filename} has an invalid delivery histogram pair")
            micros = _integer(sample[0], f"record {filename}.delivery_us[{sample_index}].time", positive=True)
            count = _integer(sample[1], f"record {filename}.delivery_us[{sample_index}].count", positive=True)
            if count > 0xFFFFFFFF:
                raise ValueError(f"record {filename} histogram bin count exceeds uint32")
            if micros <= previous:
                raise ValueError(f"record {filename} delivery histogram is not strictly rising")
            previous = micros
            total += count
            normalized_samples.append([micros, count])

        summary = _keys(value=cell["summary"], expected={"quanta", "worst_us", "p95_us", "p99_us"}, label=f"record {filename}.cells[{index}].summary")
        if _integer(summary["quanta"], "summary.quanta") != total or _integer(summary["worst_us"], "summary.worst_us") != previous:
            raise ValueError(f"record {filename} delivery summary does not match its histogram")
        if _integer(summary["p95_us"], "summary.p95_us") != _percentile(normalized_samples, 95):
            raise ValueError(f"record {filename} p95 summary does not match its histogram")
        if _integer(summary["p99_us"], "summary.p99_us") != _percentile(normalized_samples, 99):
            raise ValueError(f"record {filename} p99 summary does not match its histogram")
        if cell["passed"]:
            if callbacks < 10_000:
                raise ValueError(f"{label} has insufficient paced callbacks")
            if total < _CALIBRATION_QUANTA_PER_LANE * instances:
                raise ValueError(f"{label} has insufficient delivery evidence")
            measured, remainder = divmod(total, instances)
            if remainder:
                raise ValueError(f"{label} delivery total is not divisible by the stream count")
            if callbacks != _measured_callbacks(rate, block, measured):
                raise ValueError(f"{label} paced callback count disagrees with the measured quanta")
            passed_keys.add(key)
        else:
            _check_failed_counts(rate, block, instances, callbacks, total, missed, late, invalid)
    if seen != _EXPECTED_CELLS:
        raise ValueError(f"record {filename} does not cover the required 12 cells")
    # Both lane counts depend on the rate baseline and the exact four-stream
    # cell. A passing observation alone cannot qualify a shape in this record.
    if filename not in _EVIDENCE_ONLY and not any(
            (rate, 128, 1) in passed_keys and (rate, block, 4) in passed_keys
            for rate, block in _EXPECTED_TIMINGS):
        raise ValueError(f"record {filename} has no eligible rate/block pair")
    return value


def _validate_timings(timings: Any, filename: str, target: tuple[str, str],
                      allowances: dict[tuple[str, str], int],
                      worker_pins: dict[tuple[str, str], str]) -> None:
    # Only the independent worker evidence assembler may supply an exclusion.
    # All excluded rows on one target must point to the same worker evidence.
    if not isinstance(timings, list) or len(timings) != 9:
        raise ValueError(f"manifest {filename} must contain exactly 9 timings")
    seen: set[tuple[int, int]] = set()
    for index, value in enumerate(timings):
        label = f"manifest {filename}.timings[{index}]"
        negative = isinstance(value, dict) and "worker_unavailable_sha256" in value
        fields = {"worker_unavailable_sha256"} if negative else {"single", "four"}
        timing = _keys(value, {"sample_rate", "block_frames"} | fields, label)
        rate = _integer(timing["sample_rate"], f"{label}.sample_rate")
        block = _integer(timing["block_frames"], f"{label}.block_frames")
        if (rate, block) not in _EXPECTED_TIMINGS:
            raise ValueError(f"manifest {filename} has a noncanonical timing key")
        if (rate, block) in seen:
            raise ValueError(f"manifest {filename} has duplicate timing keys")
        seen.add((rate, block))
        if negative:
            digest = _digest(timing["worker_unavailable_sha256"], f"{label}.worker_unavailable_sha256")
            if digest == "0" * 64:
                raise ValueError(f"{label}.worker_unavailable_sha256 must be nonzero")
            if worker_pins.setdefault(target, digest) != digest:
                raise ValueError(f"conflicting worker manifest digests for {target[0]}-{target[1]}")
            continue
        for name in ("single", "four"):
            lane = _keys(timing[name], {"submission_allowance_ns", "shortest_outer_gap_ns"}, f"{label}.{name}")
            allowance = _integer(lane["submission_allowance_ns"], f"{label}.{name}.submission_allowance_ns", positive=True)
            if allowances.setdefault(target, allowance) != allowance:
                raise ValueError(f"submission allowance is not common for {target[0]}-{target[1]}")
            # Preserve the original gap. The selector caps it at the nominal period.
            _integer(lane["shortest_outer_gap_ns"], f"{label}.{name}.shortest_outer_gap_ns", positive=True)
    if seen != _EXPECTED_TIMINGS:
        raise ValueError(f"manifest {filename} does not cover all nine timing keys")


def _timing_row(timing: dict[str, Any]) -> tuple[int, int, int, int, int, int, bytes]:
    rate, block = timing["sample_rate"], timing["block_frames"]
    if "worker_unavailable_sha256" in timing:
        return rate, block, 0, 0, 0, 0, bytes.fromhex(timing["worker_unavailable_sha256"])
    single, four = timing["single"], timing["four"]
    return (rate, block, single["submission_allowance_ns"], single["shortest_outer_gap_ns"],
            four["submission_allowance_ns"], four["shortest_outer_gap_ns"], bytes(32))


def _has_selectable_timing_pair(record: dict[str, Any], timings: list[dict[str, Any]]) -> bool:
    cells = {
        (cell["host_sample_rate"], cell["host_block_size"], cell["instances"]): cell
        for cell in record["cells"]
    }
    for timing in timings:
        if "worker_unavailable_sha256" in timing:
            continue
        rate = timing["sample_rate"]
        block = timing["block_frames"]
        baseline = cells[(rate, 128, 1)]
        four = cells[(rate, block, 4)]
        if not baseline["passed"] or not four["passed"]:
            continue

        # Keep this calculation in lockstep with measuredCallbackTiming in
        # native/src/A2CallbackTiming.hpp. A positive gap is insufficient when
        # the provider reserve and measured delivery time leave no strict
        # integer callback window.
        worst_delivery_us = max(baseline["summary"]["worst_us"], four["summary"]["worst_us"])
        submission_allowance_ns = max(
            timing["single"]["submission_allowance_ns"],
            timing["four"]["submission_allowance_ns"],
        )
        shortest_outer_gap_ns = min(
            timing["single"]["shortest_outer_gap_ns"],
            timing["four"]["shortest_outer_gap_ns"],
        )
        brought = block * 48_000
        needed = rate * 128
        callbacks = LEAD_BLOCKS * needed // brought
        high = min(1_000_000_000 * block // rate, shortest_outer_gap_ns)
        available = callbacks * high
        if (submission_allowance_ns >= available or
                worst_delivery_us > (available - submission_allowance_ns) // 1_200):
            continue
        required = worst_delivery_us * 1_200 + submission_allowance_ns
        low = (required + callbacks - 1) // callbacks
        if low + 1 < high:
            return True
    return False


def _validate_runtime_timing(record: dict[str, Any], timings: list[dict[str, Any]], filename: str) -> None:
    if filename not in _EVIDENCE_ONLY and not _has_selectable_timing_pair(record, timings):
        raise ValueError(f"record {filename} has no selectable timing window")


def _cpp_string(value: str) -> str:
    return '"' + value.replace("\\", "\\\\").replace('"', '\\"') + '"'


def _cpp_record(value: dict[str, Any], filename: str, digest: str, tier: str, timings: list[dict[str, Any]]) -> str:
    cells = sorted(value["cells"], key=lambda cell: (cell["host_sample_rate"], cell["host_block_size"], cell["instances"]))
    cell_lines = []
    for cell in cells:
        summary = cell["summary"]
        cell_lines.append(
            "        {{{}, {}, {}, {}, {}, {}, {}}}".format(
                cell["host_sample_rate"], cell["host_block_size"], cell["instances"],
                summary["worst_us"], cell["paced_callbacks"], summary["quanta"],
                "true" if cell["passed"] else "false",
            )
        )
    timing_lines = []
    for timing in sorted(timings, key=lambda item: (item["sample_rate"], item["block_frames"])):
        rate, block, one_ns, one_gap, four_ns, four_gap, excluded = _timing_row(timing)
        if any(excluded):
            digest_bytes = ", ".join(f"0x{byte:02x}" for byte in excluded)
            timing_lines.append(f"        {{{rate}, {block}, {{}}, {{}}, {{{digest_bytes}}}}}")
        else:
            timing_lines.append(f"        {{{rate}, {block}, {{{one_ns}, {one_gap}}}, {{{four_ns}, {four_gap}}}}}")
    return """    {{{}, {}, {},
     {{{{
{},
     }}}},
     {{{{
{}
     }}}} }}""".format(
        _cpp_string(filename), _cpp_string(digest), _cpp_string(tier),
        ",\n".join(cell_lines), ",\n".join(timing_lines),
    )


def _validated_approvals(data: bytes, records: dict[str, bytes], sdk_version: str, provider_build: str,
                         pins: dict[str, str] | None = None):
    """Check all staged records before either output can omit evidence-only rows."""
    _text(sdk_version, "sdk_version", pattern=_BUILD_ID)
    _text(provider_build, "provider_build", pattern=_BUILD_ID)
    manifest = _keys(_load_json(data, "approval manifest"),
                     {"sdk_version", "provider_build", "lead_blocks", "records"}, "approval manifest")
    if _integer(manifest["lead_blocks"], "lead_blocks", positive=True) != LEAD_BLOCKS:
        raise ValueError("approval manifest lead_blocks does not match the A2 provider")
    if manifest["sdk_version"] != sdk_version or manifest["provider_build"] != provider_build:
        raise ValueError("approval manifest version does not match the supplied release pins")
    if not isinstance(records, dict) or any(type(raw) is not bytes for raw in records.values()):
        raise ValueError("every staged record must be bytes")
    external_pins = pins is not None
    if not external_pins:
        pins = {name: hashlib.sha256(raw).hexdigest() for name, raw in records.items()}
    if not isinstance(pins, dict):
        raise ValueError("pins and records must be dictionaries")

    pin_names: set[str] = set()
    for name, digest in pins.items():
        _filename(name)
        if name.lower() in pin_names:
            raise ValueError(f"duplicate or case-colliding pinned filename: {name}")
        pin_names.add(name.lower())
        _digest(digest, f"pin {name}")
    if set(records) != set(pins):
        raise ValueError("records and pins must have the same filenames")

    validated = {}
    revisions = set()
    devices = {}
    programs = {}
    allowances: dict[tuple[str, str], int] = {}
    worker_pins: dict[tuple[str, str], str] = {}
    targets: dict[tuple[str, str], set[str]] = {}
    manifest_records = manifest["records"]
    if not isinstance(manifest_records, list) or not manifest_records:
        raise ValueError("approval manifest records must be a nonempty list")
    entries: dict[str, tuple[str, list[dict[str, Any]]]] = {}
    for index, entry_value in enumerate(manifest_records):
        entry = _keys(entry_value, {"filename", "sha256", "timings"}, f"approval manifest records[{index}]")
        filename = _text(entry["filename"], f"approval manifest records[{index}].filename")
        identity = _filename(filename)
        if filename.lower() in {existing.lower() for existing in entries}:
            raise ValueError(f"duplicate or case-colliding manifest filename: {filename}")
        digest = _digest(entry["sha256"], f"approval manifest {filename}.sha256")
        if external_pins and (filename not in pins or pins[filename] != digest):
            raise ValueError(f"manifest and pin digest mismatch for {filename}")
        if filename not in records or hashlib.sha256(records[filename]).hexdigest() != digest:
            raise ValueError(f"staged record hash mismatch for {filename}")
        timings = entry["timings"]
        target = identity[:2]
        targets.setdefault(target, set()).add(identity[2])
        _validate_timings(timings, filename, target, allowances, worker_pins)
        record = _validate_record(records[filename], identity[2], filename)
        sdk = record["sdk"]
        revisions.add((sdk["revision"], sdk["dawn_revision"]))
        if len(revisions) != 1:
            raise ValueError("calibration records disagree on SDK or Dawn revision")
        # Match Pulp same_gpu. The native registry ID lasts only until
        # restart. Each signed-off record digest still covers that field.
        stable_gpu = {key: value for key, value in record["gpu"].items() if key != "registry_id"}
        if devices.setdefault(target, stable_gpu) != stable_gpu:
            raise ValueError("calibration records disagree on the target GPU")
        program = sdk["a2_program_sha256"]
        if programs.setdefault(identity[2], program) != program:
            raise ValueError("calibration records disagree on the A2 program")
        _validate_runtime_timing(record, timings, filename)
        validated[filename] = record
        entries[filename] = (identity[2], timings)

    if set(entries) != set(pins) or set(entries) != set(records):
        raise ValueError("manifest, pins, and staged records must be bijective")

    if any(tiers != {"lite", "full"} for tiers in targets.values()):
        raise ValueError("each canonical target must have both lite and full records")

    if not entries.keys() - _EVIDENCE_ONLY:
        raise ValueError("no eligible timing approvals")
    return validated, entries, pins


def timing_link_blob(data: bytes, records: dict[str, bytes], sdk_version: str,
                    provider_build: str, calibration_sha256: str,
                    timing_sha256: str, identity: bytes) -> bytes:
    """Serialize the numeric rows that must survive into every Darwin image.

    This format deliberately contains no C++ pointers or ABI-dependent objects.
    The generated C++ table and this section are emitted from the same validated
    manifest, while the release verifier compares the section with a fresh
    serialization of the independent inputs.
    """
    if not _SHA256.fullmatch(calibration_sha256) or not _SHA256.fullmatch(timing_sha256):
        raise ValueError("expected independent approval hashes")
    if type(identity) is not bytes or len(identity) >= LINK_IDENTITY_SIZE:
        raise ValueError("timing identity exceeds linked-section capacity")
    validated, entries, digests = _validated_approvals(data, records, sdk_version, provider_build)
    rows = []
    for filename, (kind, timings) in entries.items():
        record = validated[filename]
        digest = digests[filename]
        if filename in _EVIDENCE_ONLY:
            continue
        cells = sorted(record["cells"],
                       key=lambda cell: (cell["host_sample_rate"], cell["host_block_size"], cell["instances"]))
        cell_bytes = b"".join(LINK_CELL.pack(
            cell["host_sample_rate"], cell["host_block_size"], cell["instances"], 0,
            cell["summary"]["worst_us"], cell["paced_callbacks"], cell["summary"]["quanta"],
            1 if cell["passed"] else 0) for cell in cells)
        timing_bytes = b"".join(
            LINK_TIMING.pack(*_timing_row(timing))
            for timing in sorted(timings, key=lambda item: (item["sample_rate"], item["block_frames"])))
        tier = kind.encode("ascii")
        if len(filename.encode("utf-8")) >= LINK_RECORD_NAME_SIZE:
            raise ValueError("record filename exceeds linked-section capacity")
        rows.append((filename, LINK_RECORD_PREFIX.pack(filename.encode("utf-8"), bytes.fromhex(digest),
                                                       tier + b"\0" * (8 - len(tier))) +
                     cell_bytes + timing_bytes))
    if not rows:
        raise ValueError("no eligible timing approvals")
    identity_field = identity + b"\0" * (LINK_IDENTITY_SIZE - len(identity))
    header = LINK_HEADER.pack(LINK_MAGIC.ljust(LINK_MAGIC_SIZE, b"\0"), 3, len(rows),
                              LINK_RECORD_PREFIX.size + 12 * LINK_CELL.size + 9 * LINK_TIMING.size,
                              len(identity))
    return (header + bytes.fromhex(calibration_sha256) + bytes.fromhex(timing_sha256) +
            identity_field + b"".join(row for _, row in sorted(rows)))


def timing_link_checksum(blob: bytes) -> int:
    """Return the FNV-1a checksum of the linked numeric rows."""
    header_size = LINK_HEADER.size + 32 + 32 + LINK_IDENTITY_SIZE
    record_size = LINK_RECORD_PREFIX.size + 12 * LINK_CELL.size + 9 * LINK_TIMING.size
    if len(blob) < header_size:
        raise ValueError("linked timing blob is truncated")
    magic, version, count, declared_size, _ = LINK_HEADER.unpack_from(blob)
    if not (magic == LINK_MAGIC.ljust(LINK_MAGIC_SIZE, b"\0") and version == 3 and declared_size == record_size and
            len(blob) == header_size + count * record_size):
        raise ValueError("invalid linked timing blob shape")
    value = 14695981039346656037
    for record_offset in range(header_size, len(blob), record_size):
        name, digest, tier = LINK_RECORD_PREFIX.unpack_from(blob, record_offset)
        # C++ MeasuredTimingApproval stores the lowercase hexadecimal text.
        for field in (name.split(b"\0", 1)[0], digest.hex().encode("ascii"), tier.split(b"\0", 1)[0]):
            for byte in field:
                value = ((value ^ byte) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
        numeric = record_offset + LINK_RECORD_PREFIX.size
        for offset in range(numeric, numeric + 12 * LINK_CELL.size, LINK_CELL.size):
            rate, block, instances, _, worst, callbacks, quanta, passed = LINK_CELL.unpack_from(blob, offset)
            fields = struct.pack("<IIIQQQB", rate, block, instances, worst, callbacks, quanta, passed)
            for byte in fields:
                value = ((value ^ byte) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
        for offset in range(numeric + 12 * LINK_CELL.size,
                            numeric + 12 * LINK_CELL.size + 9 * LINK_TIMING.size,
                            LINK_TIMING.size):
            fields = LINK_TIMING.pack(*LINK_TIMING.unpack_from(blob, offset))
            for byte in fields:
                value = ((value ^ byte) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return value


def measured_header(data: bytes, pins: dict[str, str], records: dict[str, bytes], sdk_version: str, provider_build: str) -> bytes:
    """Validate pinned calibration evidence and return ``A2MeasuredTimingApprovals.hpp`` bytes."""
    if not isinstance(pins, dict):
        raise ValueError("pins and records must be dictionaries")
    validated, entries, _ = _validated_approvals(data, records, sdk_version, provider_build, pins)

    header_entries = ",\n".join(
        _cpp_record(validated[filename], filename, pins[filename], tier, timings)
        for filename, (tier, timings) in sorted(entries.items()) if filename not in _EVIDENCE_ONLY
    )
    result = """#pragma once

#include \"A2TimingSelection.hpp\"

namespace t3k::a2 {

static_assert(a2LeadBlocks == __LEAD__);
inline constexpr auto a2MeasuredTimingApprovals =
    std::to_array<MeasuredTimingApproval>({
__ENTRIES__,
});

} // namespace t3k::a2
""".replace("__LEAD__", str(LEAD_BLOCKS)).replace("__ENTRIES__", header_entries)
    return result.encode("utf-8")
