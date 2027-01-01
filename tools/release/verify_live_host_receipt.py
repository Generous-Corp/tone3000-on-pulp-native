"""Read-only consistency checks for recorded TONE3000 live-host observations.

The caller pins the approved installer receipt and previously checked manifests.
We measure installed files. Process, playback and UI observations remain operator
evidence. This command cannot run hosts or authorize a release. Its explicit A2
route checks that supplied live evidence covers one declared tier.
"""
from __future__ import annotations

from datetime import datetime, timezone
from functools import partial
import hashlib
from itertools import product
import json
from pathlib import Path
import plistlib
import re
import stat
import sys
from types import SimpleNamespace
from xml.parsers.expat import ExpatError

import a2_release_timing
from stage_a2_calibration import RELEASE_A2_PAIRS
import live_a2_capture
import live_a2_replay
import live_a2_evidence as private
import validate_v004 as installer
from live_receipt_schema import (
    BLOCK_SIZES, INSTANCE_COUNTS, MAX_FUTURE_SKEW, MAX_RECEIPT_AGE,
    PINNED_FIXTURE_SHA256, RATES, REQUIRED_RECEIPT_FIELDS, SIGNIN_FIELDS, SIGNIN_RECORD_FIELDS,
    SIGNIN_SCHEMA, RESULT_FIELDS,
    a2_worker_counts, digest_value, object_value, observation_value, path_name, require, text_value, timestamp_value,
    grouped_identities, REQUIRED_PROVENANCE, validate_a1_gpu_binding, validate_required_observation, STRICT_OBSERVATIONS,
)

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "native" / "tools"))
try:
    from a2_nam_identity import MAX_NAM_BYTES, selected_model_identity
    from tone3000_bundle_hash import read_regular_file, sha256 as bundle_sha256
    from live_tiers import CPU_RELEASE_STATUS, check_tiers
finally:
    sys.path.pop(0)

UINT32_MAX = (1 << 32) - 1
HOSTS = {"Standalone": "standalone", "AU": "logic", "VST3": "reaper",
         "CLAP": "reaper", "AAX": "pro_tools"}
INSTALLED = {fmt: Path("/") / path for path, fmt in installer.BUNDLES.items()}
# Every combination is a release cell. There is no list to edit or to shorten.
CELLS = set(product(HOSTS, RATES, BLOCK_SIZES, INSTANCE_COUNTS))
# A release with A2 on the CPU needs two tests per format, each with its GPU setting for A2.
CPU_GPU_SETTING = {(48000, 128, 1): False, (44100, 32, 4): True}
CPU_CELLS = {(fmt, *setting) for fmt in HOSTS for setting in CPU_GPU_SETTING}


def release_cells(approved):
    return CPU_CELLS if a2_on_cpu(approved) else CELLS


def cpu_absent_fields(fmt):
    """A test of A2 on the CPU renders no file, and Standalone plays a live input instead of the pinned file."""
    return {"rendered_output_sha256"} | ({"fixture_sha256"} if fmt == "Standalone" else set())


def a2_on_cpu(approved):
    return getattr(approved, "a2_execution", None) == "cpu"


def gpu_instance_count(fmt, instances):
    """Ordinary tier observations use separate Standalone copies. Explicit A2 captures check every lane."""
    return 1 if fmt == "Standalone" else instances


HOST_IDS = {"standalone": installer.BUNDLE_ID, "logic": "com.apple.logic10",
            "reaper": "com.cockos.reaper", "pro_tools": "com.avid.ProTools"}
HOST_FIELDS = ("path", "bundle_id", "version", "build")
ORDINARY_INPUTS = ("manifest", "manifest_sha256", "receipt", "receipt_sha256",
                   "signin_record", "signin_record_sha256")
CAPTURE_INPUTS = ORDINARY_INPUTS + ("a2_capture", "a2_capture_sha256")
CELL_INPUTS = CAPTURE_INPUTS + ("a2_replay", "a2_replay_sha256")
# Matched against a key with its separators removed, so no spelling slips past.
SIGNIN_CLAIM = re.compile(r"catalogauth|log(ged|s)?(in|out)|sign(ed|s)?(in|out)(?!g)")
# What a cell records itself, and everything an ordinary cell may state.
# A2 tier cells have their own closed set.
CELL_RECEIPT_FIELDS = REQUIRED_RECEIPT_FIELDS.difference(SIGNIN_FIELDS) | {"signin_record_sha256"}
# What the tier observations state for themselves. A second, top-level statement would go unchecked.
TIER_STATED_FIELDS = {"model_sha256", "reported_pdc_samples", "impulse_latency_frames"}
ORDINARY_RECEIPT_FIELDS = CELL_RECEIPT_FIELDS | {
    "schema", "status", "claims", "prepared_only", "diagnostic_only", "blocking_readback",
    "diagnostic_probe", "private_probe", "host", "format", "package_sha256", "provenance",
    "render_source", "model_sha256", "reported_pdc_samples", "a1_gpu_binding", "a1_gpu_observation", "tier_observations"}
# The fixed qualification fixture contains both children. The file digest
# alone cannot identify which child the operator selected.
# One A2 stage per independent instance. Five lead quanta plus one
# adapter quantum. Match validate-a2-admission.py, excluding rate conversion.
A2_STAGE_DELAY = (5 + 1) * 128
A2_ADDED_LATENCY = {rate: (A2_STAGE_DELAY * rate + 24000) // 48000 for rate in RATES}
A2_TOTAL_PDC = {44100: 735, 48000: 768, 96000: 1612}
A2_MODEL_SHA256 = "0c09c293df07f6e0871b4215f6bfc788f57509bf08b0b5a5ed2bbac04fc70967"
A2_MODEL_IDS = {
    "A2Lite": "tone3000-a2-lite-0-c6b2af108df838d35ae5ef9702a6392844ae75668b917c211663fece0418d77f",
    "A2Full": "tone3000-a2-full-1-bfe83dd1e3054eedc1ac98c388735ddb379ce1ba70ce2359785d4b965aa73949",
}
UNINTERRUPTED_GPU = re.compile(r"GPU audio · GPU blocks [1-9][0-9]* · Fallback 0 · \+[1-9][0-9]* samples")


def a2_status(blocks, added):
    """The full Audio Stats line of a processor whose single A2 stage plays from the GPU."""
    return f"GPU audio · GPU blocks {blocks} · Fallback 0 · A2 workers realtime 1 · SDK fallback 0 · +{added} samples"


UNINTERRUPTED_A2 = re.compile(re.escape(a2_status("N", "N")).replace("N", "[1-9][0-9]*"))


def check_a2_worker(status, stages=1):
    """Every A2 stage needs its own worker. The timing evidence covers no other one."""
    workers = a2_worker_counts(status)
    require(workers is not None and sum(workers) == stages, "A2 status must name one worker for each A2 stage")
    require(workers[1] == 0, "an A2 stream on the SDK's fallback worker does not qualify: "
            "the approved timing evidence does not cover that worker")


def read_json(path: Path, pin=None, *, role="evidence JSON", limit=private.JSON_LIMIT, check_opened=None):
    """Use the same checked bytes for hashing and parsing."""
    reader = read_regular_file if check_opened is None else partial(read_regular_file, check_opened=check_opened)
    data = private.bounded(path, limit, role, reader=reader, absolute=False)
    if pin is not None:
        require(hashlib.sha256(data).hexdigest() == digest_value(pin, "SHA-256"),
                f"SHA-256 mismatch for {role}")
    result = json.loads(private.json_text(data), object_pairs_hook=installer.unique_fields)
    json.dumps(result, allow_nan=False)
    return result


def read_a2_nam(path: Path, pin: str) -> bytes:
    """Read one independently pinned serialized A2 NAM at the evidence boundary."""
    require(pin == A2_MODEL_SHA256, "A2 model is not bound to the pinned reference NAM")
    return private.bounded(path, MAX_NAM_BYTES, "A2 NAM", reader=read_regular_file)


EVIDENCE_ERRORS = (OSError, ValueError, KeyError, TypeError, AttributeError, RecursionError,
                   OverflowError, ExpatError, plistlib.InvalidFileException, EOFError)


# Only complete, known diagnostics can cross a CLI boundary. Even a printable
# basename without separators can contain private evidence.
LIVE_DIAGNOSTICS = {
    "an A2 tier preflight requires release version 0.0.5",
    "v0.0.4 requires a2_execution=cpu and no other a2_ installer fields",
    "v0.0.5 requires A2 GPU evidence",
    "unexpected fields in provenance", "bundle differs from pinned installer payload",
    "bundle changed during preflight", "host Info.plist is too large or changed while reading",
    "bundle file is too large or changed while reading", "live media is too large or changed while reading",
    *(f"{fmt}: {reason}" for fmt in HOSTS for reason in (
        "expected the bundle icon to resolve to Resources/AppIcon.icns",
        "wrong bundle identity, version or executable", "dirty or mismatched product provenance",
        "dirty or mismatched SDK/Vellum provenance")),
    "A2 calibration arguments require an explicit tier",
    "A2 coverage requires an explicit realtime A2 claim and a verified tier",
    "A2 tier requires calibration receipt, provider build and timing manifest",
    "a2_capture SHA-256 must be non-empty text", "a2_capture must be non-empty text",
    "cannot mix collection and single-cell options", "incomplete release matrix",
    "expected a physical A2 NAM path", "expected a single-link regular file for A2 NAM",
    "A2 NAM exceeds size limit", "installer receipt is too large or changed while reading",
    "wrong host for format", "host missing or malformed", "observed host differs from manifest",
    "expected an app path", "expected an absolute host app path", "observed host missing",
    "host app identity changed", "standalone must be its own host", "host build changed across formats",
    *(f"{host} host {reason}" for host in HOSTS.values() for reason in ("missing or malformed", "identity changed")),
    "missing or incomplete A2 raw lane pins", "empty A2 raw lane pin", "reused A2 raw lane pin",
    "A2 replay pin differs from receipt", "incorrect A2 replay fields or schema", "unreviewed A2 producer pin",
    "incorrect A2 raw lane count", "A2 fixture source pin mismatch", "invalid A2 replay evidence",
    "A2 producer replay differs from the pinned capture bytes", "raw A2 lane export reused across cells",
    "release A2 producer SHA-256 mismatch", "expected lane-evidence.json",
    *(f"raw lane {i} {reason}" for i in range(4) for reason in ("requires raw.json", "pin or path mismatch")),
    "the original frames must be a whole number",
    "quad outer Mach intervals overlap", "quad lane Mach intervals overlap",
    "invalid Mach timebase components", "Mach timebase conversion exceeds uint64",
    "quad lanes overlapped inside one outer callback",
    "GPU delivery violates per-callback pacing or one continuous resampler phase",
    *(f"expected installer receipt for TONE3000 {version}" for version in installer.RELEASE_VERSIONS),
    *(f"expected a physical raw lane {i} path" for i in range(4)),
    *(f"SHA-256 mismatch for raw lane {i}" for i in range(4)),
}


def evidence_error(error):
    """Return only fixed role labels, never arbitrary exception text."""
    if isinstance(error, ValueError):
        message = str(error)
        if message in LIVE_DIAGNOSTICS:
            return message
        if message.startswith("SHA-256 mismatch for "):
            return "live evidence SHA-256 mismatch"
    return "invalid or unavailable live evidence"


LIVE_RELEASE_VERSIONS = installer.RELEASE_VERSIONS


def add_release_version(parser):
    parser.add_argument("--release-version", choices=LIVE_RELEASE_VERSIONS, default=installer.VERSION,
                        help="Expected TONE3000 release version (default: %(default)s)")


def read_installer(path, pin, *, release_version=installer.VERSION):
    digest_value(pin, "installer receipt SHA-256")
    record = object_value(read_json(path, pin), "installer receipt")
    installer.require_retail_aax(record)
    installer.require_retail_bundle_inventory(record)
    require(release_version in LIVE_RELEASE_VERSIONS and record.get("version") == release_version,
            f"expected installer receipt for TONE3000 {release_version}")
    require(type(record.get("package_size")) is int and record["package_size"] > 0
            and re.fullmatch("[A-Z0-9]{10}", record["team"])
            and record.get("a2_execution", "cpu") == "cpu", "invalid installer receipt")
    digest_value(record["package_sha256"], "package SHA-256")
    observation_value(record, "installer receipt")
    # The selected version is caller input. A rehashed receipt cannot
    # select a different SDK policy or shorten a GPU release to CPU cells.
    require("release_version" not in record, "unexpected installer release_version override")
    installer.verify_archive_pins(SimpleNamespace(**record, release_version=release_version))
    approved = SimpleNamespace(**record)
    if release_version == "0.0.5":
        require("a2_execution" not in record, "v0.0.5 requires A2 GPU evidence")
        check_a2_installer_pins(approved)
    return approved


PROVENANCE_FIELDS = {*REQUIRED_PROVENANCE, "codesign_identity"}


def check_provenance(approved, manifest, receipt):
    expected = dict(source_commit=approved.source, pulp_version=approved.sdk,
                    pulp_source_commit=approved.pulp, pulp_sdk_archive_sha256=approved.sdk_archive_sha256,
                    vellum_version=approved.vellum_version, vellum_archive_sha256=approved.vellum_archive_sha256)
    require(receipt.get("package_sha256") == approved.package_sha256,
            "receipt package SHA-256 differs from approved installer")
    for row in (manifest, receipt):
        provenance = object_value(row.get("provenance"), "provenance")
        require(set(provenance) <= PROVENANCE_FIELDS and all(item is None or type(item) is str for item in provenance.values()),
                "unexpected fields in provenance")
        observation_value(provenance, "provenance")
        for key, value in expected.items():
            require(provenance.get(key) == value, f"provenance {key} differs from approved installer")
    authority = text_value(manifest["provenance"].get("codesign_identity"), "signing inventory")
    require(re.fullmatch(rf"Developer ID Application: [^\n]+ \({approved.team}\)", authority)
            and receipt["provenance"].get("codesign_identity", authority) == authority,
            "signing inventory differs from approved installer team")
    return expected


def check_matrix(matrix):
    def exact(items, allowed, kind, name):
        require(isinstance(items, list) and len(items) == len(allowed)
                and all(type(value) is kind for value in items) and set(items) == allowed,
                f"manifest matrix must contain the complete {name} set")

    exact(matrix.get("sample_rates_hz"), RATES, int, "sample rates")
    exact(matrix.get("block_sizes"), BLOCK_SIZES, int, "block sizes")
    exact(matrix.get("instances"), INSTANCE_COUNTS, int, "instances")
    exact(matrix.get("required_receipts"), REQUIRED_RECEIPT_FIELDS, str, "receipt fields")
    rows = matrix.get("host_formats")
    require(isinstance(rows, list) and len(rows) == len(HOSTS), "incomplete host formats")
    pairs = {}
    for row in rows:
        row = object_value(row, "host format")
        exact(row.get("rates_hz"), RATES, int, "host rates")
        pairs[text_value(row.get("format"), "format")] = row.get("host")
    require(pairs == HOSTS, "expected each canonical host and format exactly once")


def check_observations(manifest, receipt, provenance, *, on_cpu=False):
    require(manifest.get("status") == "prepared_only", "expected a prepared manifest")
    inventory = object_value(manifest.get("claims"), "manifest claims")
    require(set(inventory) == {"live_host_verification", "realtime_a2"}
            and inventory.get("live_host_verification") is False and inventory.get("realtime_a2") is False,
            "manifest must be an inventory only")
    require(receipt.get("schema") == "tone3000.live-host-receipt.v1"
            and receipt.get("status") == "verified", "expected a completed live-host receipt")
    observation_value(receipt, "live receipt", strict=True)
    for field in ("prepared_only", "diagnostic_only", "blocking_readback", "diagnostic_probe", "private_probe"):
        require(receipt.get(field) is False, f"receipt requires explicit {field}=false")
    claims = object_value(receipt.get("claims"), "claims")
    require(set(claims) == set(inventory)
            and claims.get("live_host_verification") is True and type(claims.get("realtime_a2")) is bool,
            "expected explicit live host and A2 claims")
    check_matrix(object_value(manifest.get("matrix"), "matrix"))
    stated_by_tiers = TIER_STATED_FIELDS if "tier_observations" in receipt else set()
    absent = cpu_absent_fields(receipt.get("format")) if on_cpu and "tier_observations" in receipt else set()
    for field in REQUIRED_RECEIPT_FIELDS.difference(SIGNIN_FIELDS, stated_by_tiers, absent):
        validate_required_observation(receipt.get(field), field, provenance, receipt.get("instance_count"))

    recorded = timestamp_value(receipt["receipt_timestamp_utc"])
    created = text_value(manifest.get("created_utc"), "manifest creation time")
    created = timestamp_value(created.removesuffix("+00:00") + "Z" if created.endswith("+00:00") else created)
    now = datetime.now(timezone.utc)
    require(now - MAX_RECEIPT_AGE <= recorded <= now + MAX_FUTURE_SKEW
            and created <= min(recorded, now) + MAX_FUTURE_SKEW,
            "receipt time outside prepared observation window")
    fixture = object_value(manifest.get("fixture"), "fixture")
    observation_value(fixture, "fixture")
    fixture_path = Path(text_value(fixture.get("path"), "fixture path"))
    require(all(fixture.get(k) is True for k in ("present", "readable", "valid_pinned_stereo_48k"))
            and fixture_path.is_absolute() and fixture_path.is_file()
            and fixture.get("channels") == 2 and fixture.get("sample_rate_hz") == 48000
            and fixture.get("expected_sha256") == PINNED_FIXTURE_SHA256
            and fixture.get("sha256") == PINNED_FIXTURE_SHA256
            and ("fixture_sha256" in absent or receipt["fixture_sha256"] == PINNED_FIXTURE_SHA256)
            and bundle_sha256(fixture_path) == PINNED_FIXTURE_SHA256,
            "expected the pinned stereo 48 kHz fixture")

    selected = path_name(receipt["GPU_or_CPU_path"])
    eligibility = receipt["fallback_eligibility_and_reason"]
    require(eligibility.get("eligible") is True and eligibility.get("gpu_eligible") is (selected == "gpu"),
            "expected successful fallback eligibility and matching GPU availability")
    status = receipt["gpu_status_message"]
    if isinstance(status, dict):
        status = status.get("message", status.get("status"))
    label = status.strip().casefold().partition(" · ")[0]
    if selected == "gpu":
        require(label in ("gpu audio", "gpu + cpu fallback"), "GPU delivery missing")
    else:
        require(label in ("cpu audio", "cpu fallback"), "CPU status missing")
    if "render_source" in receipt:
        require(receipt["render_source"] == "live_realtime_host", "invalid live render source")
    if claims["realtime_a2"]:
        require(digest_value(receipt.get("model_sha256"), "A2 model SHA-256") != "0" * 64,
                "A2 model SHA-256 cannot be zero")
        require(selected == "gpu" and label == "gpu audio"
                and receipt.get("a2_model_variant") in A2_MODEL_IDS
                and receipt.get("a2_realtime_basis") == "live_host_observation"
                and receipt.get("a2_execution_mode") == "live_realtime_host"
                and receipt.get("render_source") == "live_realtime_host",
                "A2 claims require a live GPU host observation")
        check_a2_worker(status)
        require(UNINTERRUPTED_A2.fullmatch(status), "A2 claims require an uninterrupted live GPU status")
        added = A2_ADDED_LATENCY[receipt["sample_rate"]]
        require(status.endswith(f" · +{added} samples"), "incorrect A2 added latency for host rate")
    else:
        require(not any(key.startswith("a2_") for key in receipt),
                "A2 evidence requires an explicit A2 claim")
        require(selected == "gpu" or "model_sha256" not in receipt,
                "CPU observations cannot carry a GPU model digest")

    # A missing binding cannot turn an old GPU observation into a pass.
    a1_fields = {key for key in receipt if key.startswith("a1_")}
    if "tier_observations" in receipt:
        require(selected == ("cpu" if on_cpu else "gpu") and not claims["realtime_a2"]
                and a1_fields == ({"a1_gpu_observation"} if on_cpu and receipt["instance_count"] == 1 else set()),
                f"tier observations require {'CPU' if on_cpu else 'GPU'} delivery without an A1 binding or A2 claim, "
                "and an A1 observation only in the one-instance test of a release with A2 on the CPU")
        require(not absent & set(receipt), "a test of A2 on the CPU renders no file, and Standalone plays none: "
                f"leave out {', '.join(sorted(absent & set(receipt)))}")
        require(not TIER_STATED_FIELDS & set(receipt),
                "a cell with tier observations states no model or delay of its own")
    elif selected == "gpu" and not claims["realtime_a2"]:
        require(a1_fields == {"a1_gpu_binding"},
                "expected one A1 GPU binding and no A2 claim")
        binding = validate_a1_gpu_binding(receipt["a1_gpu_binding"], receipt["sample_rate"],
                                          receipt["gpu_status_message"], receipt["impulse_latency_frames"])
        require(receipt.get("model_sha256", binding["model_sha256"]) == binding["model_sha256"],
                "receipt model contradicts the A1 binding")
        require(UNINTERRUPTED_GPU.fullmatch(status), "expected uninterrupted A1 GPU delivery")
    else:
        require(not a1_fields, "A1 binding requires GPU delivery without an A2 claim")
    return selected


def _keys(value):
    """Every object key in a JSON value, at any depth."""
    if isinstance(value, dict):
        for key, item in value.items():
            yield key
            yield from _keys(item)
    elif isinstance(value, list):
        for item in value:
            yield from _keys(item)


# The only objects a cell may hold, each with its only keys, in every spelling
# the validators accept. None is a plain value, a dict is a further closed
# object and a list holds plain values or the objects its one shape names.
_RESULT = dict.fromkeys(RESULT_FIELDS)
_MEMBERS = [{**_RESULT, **dict.fromkeys(("instance_id", "instance", "id", "index", "name"))}]


def _object(*keys, **nested):
    return {**_RESULT, **dict.fromkeys(keys), **nested}


CELL_SHAPES = {
    "claims": dict.fromkeys(("live_host_verification", "realtime_a2")),
    "host_version_and_build": _object("present", "path", "bundle_id", "version", "build"),
    "plugin_format_and_path": _object("format", "path"),
    "loaded_module_identity": _object("module_path", "bundle_path", "bundle_sha256", "process_id"),
    "grouped_instance_membership_and_sequence": _object(**dict.fromkeys(
        ("membership", "members", "groups", "instance_membership", "sequence", "output_sequence", "order"),
        _MEMBERS)),
    "fallback_eligibility_and_reason": _object("eligible", "gpu_eligible", "reason", "eligibility_reason"),
    "grouped_deadline_and_fallback": _object("deadline_met", "within_deadline",
                                             fallback=_RESULT, fallback_result=_RESULT),
    "sdk_pulp_vellum_archive_digests": _object(
        "pulp_sdk_archive_sha256", "vellum_archive_sha256",
        pulp=_object("archive_sha256"), vellum=_object("archive_sha256")),
    "gpu_status_message": _object("path", "selected_path", "message"),
    "GPU_or_CPU_path": _object("path", "selected_path"),
    "a1_gpu_binding": dict.fromkeys(("model_sha256", "model_sample_rate", "profile", "stage_count",
                                     "lead_blocks", "stage_delay_samples", "reported_pdc_samples",
                                     "gpu_added_latency_samples")),
    **{name: _RESULT for name in STRICT_OBSERVATIONS.difference(SIGNIN_FIELDS)},
}


def _closed(value, shape, name):
    """Refuse any key or nested value the shape does not name, so no second result fits."""
    if isinstance(value, dict):
        require(isinstance(shape, dict) and set(value) <= set(shape), f"unexpected fields in {name}")
        for key, item in value.items():
            _closed(item, shape[key], f"{name}.{key}")
    elif isinstance(value, list):
        require(isinstance(shape, list), f"unexpected list in {name}")
        for item in value:
            if isinstance(item, dict):
                _closed(item, shape[0], name)
            else:
                require(type(item) in (str, int), f"unexpected list in {name}")


def check_signin(approved, manifest, manifest_pin, receipt, record, pin, fmt):
    """Bind a cell to the one sign-in observation of its format, build and source."""
    claimed = sorted({key for key in _keys(receipt) if key != "signin_record_sha256"
                      and SIGNIN_CLAIM.search(re.sub(r"[^a-z0-9]", "", key.casefold()))})
    require(not claimed, f"a cell cannot carry sign-in observations: {', '.join(claimed)}")
    if not receipt["claims"]["realtime_a2"]:
        unknown = sorted(set(receipt) - ORDINARY_RECEIPT_FIELDS)
        require(not unknown, f"unexpected receipt fields: {', '.join(unknown)}")
    for name, value in receipt.items():
        # provenance is closed in check_provenance, tier_observations and a1_gpu_observation
        # in live_tiers, and the A2 rows where they are checked.
        if name not in ("provenance", "tier_observations", "a1_gpu_observation") and not (
                receipt["claims"]["realtime_a2"] and name.startswith("a2_")):
            _closed(value, CELL_SHAPES.get(name), name)
    if not receipt["claims"]["realtime_a2"] and "reported_pdc_samples" in receipt:
        pdc = receipt["reported_pdc_samples"]
        require(type(pdc) is int and pdc >= 0, "reported PDC must be a whole number of samples")
        bound = receipt.get("a1_gpu_binding", {}).get("reported_pdc_samples", pdc)
        require(pdc == bound, "receipt PDC contradicts the A1 binding")
    stated = object_value(manifest.get("provenance"), "provenance")
    require(all(key in stated and stated[key] == value for key, value in receipt["provenance"].items()),
            "receipt provenance states something the manifest does not")
    require(receipt.get("signin_record_sha256") == pin, "cell names another sign-in record")
    require(set(record) == SIGNIN_RECORD_FIELDS, "expected exact sign-in record fields")
    require(record["schema"] == SIGNIN_SCHEMA and record["status"] == "verified",
            "expected a completed sign-in record")
    require(record["format"] == fmt and record["host"] == HOSTS[fmt],
            "sign-in record is for another format or host")
    require(record["plugin_bundle_sha256"] == approved.bundle_sha256_by_format[fmt],
            "sign-in record is for another installed bundle")
    require(record["source_commit"] == approved.source, "sign-in record is for another source commit")
    require(record["manifest_sha256"] == manifest_pin, "sign-in record is for another prepared manifest")
    for field in SIGNIN_FIELDS:
        value = record[field]
        require(value is True or (isinstance(value, dict) and set(value) == {"passed"}
                                  and value["passed"] is True),
                f"sign-in record {field} must be true or {{\"passed\":true}}")
    recorded = timestamp_value(record["recorded_timestamp_utc"])
    created = timestamp_value(re.sub(r"\+00:00$", "Z", text_value(manifest.get("created_utc"), "manifest creation time")))
    now = datetime.now(timezone.utc)
    require(now - MAX_RECEIPT_AGE <= recorded <= now + MAX_FUTURE_SKEW
            and created <= recorded,
            "sign-in record time outside prepared observation window")
    require(recorded <= timestamp_value(receipt["receipt_timestamp_utc"]),
            "sign-in record postdates the finalized cell receipt")


def host_plist(app):
    data = private.read_input(app / "Contents/Info.plist", installer.INFO_PLIST_MAX_BYTES, "host Info.plist")
    return plistlib.loads(data, dict_type=installer.PlistDictionary)


def check_host(manifest, receipt, fmt, *, release_version):
    host = HOSTS[fmt]
    require(receipt.get("host") == host, "wrong host for format")
    expected = object_value(object_value(manifest.get("hosts"), "hosts").get(host), "host")
    require(expected.get("present") is True and "error" not in expected, "host missing or malformed")
    observed = receipt["host_version_and_build"]
    require(all(expected.get(key) == observed[key] for key in HOST_FIELDS),
            "observed host differs from manifest")
    app = Path(expected["path"])
    require(app.is_absolute() and ".." not in app.parts and app.suffix == ".app", "expected an app path")
    require(observed.get("present", True) is True, "observed host missing")
    info = host_plist(app)
    require(info["CFBundleIdentifier"] == expected["bundle_id"] == HOST_IDS[host]
            and info["CFBundleShortVersionString"] == expected["version"]
            and info["CFBundleVersion"] == expected["build"], "host app identity changed")
    if fmt == "Standalone":
        require(expected["path"] == receipt["plugin_format_and_path"]["path"]
                and expected["bundle_id"] == installer.BUNDLE_ID
                and expected["version"] == expected["build"] == release_version,
                "standalone must be its own host")
    return tuple(observed[key] for key in HOST_FIELDS)


def check_installed(approved, manifest, receipt, fmt):
    plugin = object_value(manifest.get("plugin"), "plugin")
    observation_value(plugin, "manifest plug-in")
    observed = receipt["plugin_format_and_path"]
    loaded = receipt["loaded_module_identity"]
    require(plugin.get("exists") is True and plugin.get("format") == observed["format"] == fmt
            and plugin.get("path") == observed["path"] == loaded["bundle_path"],
            "bundle path or format differs from inventory")
    bundle = Path(observed["path"])
    require(observed["path"] == str(INSTALLED[fmt]),
            "unexpected installed bundle path")
    digest = plugin.get("sha256")
    require(digest == approved.bundle_sha256_by_format[fmt],
            f"{fmt} bundle differs from the pinned installer payload")
    if fmt == "AAX":
        require(digest == approved.pace_verified_aax_sha256,
                "AAX bundle differs from the PACE-verified installer payload")
    require(digest == receipt["plugin_bundle_sha256"] == loaded["bundle_sha256"] == bundle_sha256(bundle),
            "installed bundle SHA-256 mismatch")
    contents = bundle / "Contents"
    data = private.read_input(contents / "Info.plist", installer.INFO_PLIST_MAX_BYTES, "plug-in Info.plist")
    plist = plistlib.loads(data, dict_type=installer.PlistDictionary)
    require(plist["CFBundleExecutable"] == installer.NAME
            and plist["CFBundleIdentifier"] == installer.bundle_identifier(fmt)
            and plist["CFBundlePackageType"] == installer.PACKAGE_TYPES[fmt]
            and plist["CFBundleVersion"] == plist["CFBundleShortVersionString"] == approved.version
            and not any(key.startswith(installer.IDENTITY_QUALIFIERS) for key in plist),
            "installed plug-in identity differs from approved build")
    record = read_json(contents / "Resources/pulp-build-info.json")
    installer.check_build_info(record, fmt, approved, approved.sdk_archive_sha256,
                               approved.vellum_archive_sha256, release_version=approved.version)
    executable = contents / "MacOS" / installer.NAME
    require(loaded["module_path"] == str(executable), "expected the exact format executable")
    info = executable.lstat()
    require(stat.S_ISREG(info.st_mode) and info.st_mode & 0o111 and info.st_size > 0,
            "expected a regular executable")
    require(hashlib.sha256(read_regular_file(executable, info)).hexdigest() == receipt["loaded_module_sha256"],
            "loaded module SHA-256 mismatch")
    require(bundle_sha256(bundle) == digest, "bundle changed during module verification")
    parts = receipt["plugin_process_identity"].split()
    fields = dict(item.split("=", 1) for item in parts)
    require(len(fields) == len(parts) and set(fields) <= {"pid", "name"},
            "expected process pid and optional name only")
    require(int(fields["pid"]) == loaded["process_id"], "loaded module PID mismatch")


def check_a2_installer_pins(approved):
    pair = getattr(approved, "a2_release_pair", None)
    require(isinstance(pair, list) and len(pair) == 2 and all(isinstance(name, str) for name in pair)
            and pair == a2_release_timing.supported_pair(pair),
            "expected an approved, ordered Lite/Full pair for one model and OS build")
    reviewed = RELEASE_A2_PAIRS.get(getattr(approved, "version", None))
    require(reviewed is not None and pair == list(reviewed),
            "installer A2 pair is not the reviewed calibration pair for this release")
    for key, name in (("a2_calibration_receipt_sha256", "installer A2 calibration receipt SHA-256"),
                      ("a2_timing_manifest_sha256", "installer A2 timing manifest SHA-256")):
        digest = digest_value(getattr(approved, key, None), name)
        require(digest != "0" * 64, f"{name} cannot be zero")
    return pair


def _a2_binding(approved, tier, evidence):
    """Recheck the installer pins against the five installed products once per invocation."""
    if tier is None:
        require(evidence is None, "A2 calibration arguments require an explicit tier")
        return None
    require(tier in A2_MODEL_IDS, "unsupported A2 tier")
    pair = check_a2_installer_pins(approved)
    require(evidence is not None, "A2 tier requires calibration receipt, provider build and timing manifest")
    args = SimpleNamespace(
        source=approved.source, sdk=approved.sdk, pulp=approved.pulp, vellum_version=approved.vellum_version,
        a2_calibration_receipt=evidence.a2_calibration_receipt,
        a2_calibration_provider_build=evidence.a2_calibration_provider_build,
        a2_timing_manifest=evidence.a2_timing_manifest,
        a2_calibration_receipt_sha256=approved.a2_calibration_receipt_sha256,
        a2_timing_manifest_sha256=approved.a2_timing_manifest_sha256,
        release_version=approved.version)
    checked = installer._read_a2_calibration_receipt(
        args, approved.sdk_archive_sha256, approved.vellum_archive_sha256)
    found = {path: (INSTALLED[fmt], False) for path, fmt in installer.BUNDLES.items()}
    verified = installer._check_a2_calibration_evidence(checked, found)
    require(verified == pair, "installed calibration does not qualify the approved A2 pair")
    name = verified[0 if tier == "A2Lite" else 1]
    return tier, name, dict(checked["records"].values())[name]


def _a2_rows(receipt, key, count):
    rows = receipt.get(key)
    require(isinstance(rows, list) and len(rows) == count,
            f"A2 evidence requires one ordered {key} row per active instance")
    return rows


def _verify_a2_receipt(receipt, tier, *, require_processor_ids):
    """Bind each observed lane to the reference child, status and playback order."""
    nam = object_value(receipt.get("a2_nam"), "a2_nam")
    require(set(nam) == {"path", "sha256"}, "expected one A2 NAM path and digest")
    path = Path(text_value(nam["path"], "A2 NAM path"))
    pin = digest_value(nam["sha256"], "A2 NAM SHA-256")
    require(pin == receipt["model_sha256"] == A2_MODEL_SHA256,
            "A2 model is not bound to the pinned reference NAM")
    count = receipt["instance_count"]
    field = "grouped_instance_membership_and_sequence"
    groups = grouped_identities(receipt[field], field, count)
    bindings = _a2_rows(receipt, "a2_instance_bindings", count)
    lanes = _a2_rows(receipt, "a2_lane_evidence", count)
    expected_id = A2_MODEL_IDS[tier]
    child = 0 if tier == "A2Lite" else 1
    identity = selected_model_identity(read_a2_nam(path, pin), expected_sha256=pin,
                                       expected_child_index=child, expected_tier=tier.removeprefix("A2"),
                                       expected_model_id=expected_id)
    require(receipt.get("a2_model_id") == identity.model_id and receipt.get("a2_model_variant") == tier,
            "A2 model is not bound to the verified serialized child")
    added = A2_ADDED_LATENCY[receipt["sample_rate"]]
    binding_fields = {"index", "group_identity", "serialized_model_sha256",
                      "selected_child_index", "model_id", "active_a2_gpu_stages"}
    if require_processor_ids:
        binding_fields.update({"process_id", "processor_id"})
        owner = receipt["loaded_module_identity"]["process_id"]
        processors = set()
    outputs, excitations = set(), set()
    for index, group in enumerate(groups):
        binding = object_value(bindings[index], "A2 instance binding")
        lane = object_value(lanes[index], "A2 lane evidence")
        for row in (binding, lane):
            require(type(row.get("index")) is int and row["index"] == index and
                    row.get("group_identity") == group, f"A2 lane {index} is not bound to its group")
        if require_processor_ids:
            require(type(binding.get("process_id")) is int and 0 < binding["process_id"] == owner <= UINT32_MAX,
                    f"Standalone A2 lane {index} must belong to the loaded app process")
            processor = binding.get("processor_id")
            require(type(processor) is int and 0 < processor <= UINT32_MAX and processor not in processors,
                    "Standalone A2 lanes require distinct positive processor IDs")
            processors.add(processor)
        require(set(binding) == binding_fields and type(binding.get("active_a2_gpu_stages")) is int
                and binding["active_a2_gpu_stages"] == 1,
                "A2 evidence requires one stage per instance, never a serial chain")
        require(binding["model_id"] == expected_id and binding["serialized_model_sha256"] == pin and
                type(binding["selected_child_index"]) is int and binding["selected_child_index"] == child,
                "A2 instances cannot mix serialized child selections")
        require(set(lane) == {"index", "group_identity", "output_sha256", "excitation_sha256", "gpu_status",
                              "added_latency_samples", "fallback_blocks", "gpu_blocks", "deadline_met"},
                "expected exact A2 lane fields")
        output = digest_value(lane["output_sha256"], "A2 lane output")
        excitation = digest_value(lane["excitation_sha256"], "A2 lane excitation")
        require("0" * 64 not in (output, excitation) and output != excitation,
                "expected nonzero distinct A2 input and output digests")
        require(type(lane["added_latency_samples"]) is int and lane["added_latency_samples"] == added,
                f"A2 lane {index} has a mismatched GPU delay")
        require(type(lane["fallback_blocks"]) is int and lane["fallback_blocks"] == 0,
                f"A2 lane {index} reports fallback delivery")
        blocks = lane["gpu_blocks"]
        check_a2_worker(text_value(lane["gpu_status"], "A2 lane status"), binding["active_a2_gpu_stages"])
        require(type(blocks) is int and blocks > 0 and lane["gpu_status"] == a2_status(blocks, added),
                f"A2 lane {index} needs matching GPU blocks and status")
        require(lane["deadline_met"] is True, f"A2 lane {index} missed its deadline")
        outputs.add(output)
        excitations.add(excitation)
    require(len(outputs) == len(excitations) == count and outputs.isdisjoint(excitations),
            "A2 instances require distinct lane output and excitation digests")
    status = receipt["gpu_status_message"]
    if isinstance(status, dict):
        status = status.get("message", status.get("status"))
    require(lanes[0]["gpu_status"] == status, "A2 primary lane status does not match the observation")
    return identity


def verify(approved, item, *, a2_tier=None, evidence=None):
    return _verify(approved, item, _a2_binding(approved, a2_tier, evidence))


def _verify(approved, item, a2_binding):
    """Check one manifest/receipt pair and its immutable content pins."""
    def pinned(name):
        path = Path(text_value(item.get(name), name))
        pin = digest_value(item.get(name + "_sha256"), name + " SHA-256")
        return object_value(read_json(path, pin, role=name), name)

    manifest, receipt = pinned("manifest"), pinned("receipt")
    provenance = check_provenance(approved, manifest, receipt)
    on_cpu = a2_on_cpu(approved)
    selected = check_observations(manifest, receipt, provenance, on_cpu=on_cpu)
    require(receipt["claims"]["realtime_a2"] is (a2_binding is not None),
            "A2 coverage requires an explicit realtime A2 claim and a verified tier")
    screenshots = None
    if "tier_observations" in receipt:
        setting = receipt["sample_rate"], receipt["block_size"], receipt["instance_count"]
        require(not on_cpu or setting in CPU_GPU_SETTING, "not a test of a release with A2 on the CPU")
        created = re.sub(r"\+00:00$", "Z", text_value(manifest.get("created_utc"), "manifest creation time"))
        screenshots, buttons, recorded, references = check_tiers(receipt, created=timestamp_value(created),
                                  added=A2_ADDED_LATENCY[receipt["sample_rate"]],
                                  model_sha256=A2_MODEL_SHA256, model_ids=A2_MODEL_IDS,
                                  gpu_instances=0 if on_cpu else gpu_instance_count(receipt["format"], receipt["instance_count"]),
                                  cpu_line=CPU_RELEASE_STATUS[CPU_GPU_SETTING[setting]] if on_cpu else None,
                                  instance_ids=grouped_identities(
                                      receipt["grouped_instance_membership_and_sequence"],
                                      "grouped_instance_membership_and_sequence", receipt["instance_count"]))
    if a2_binding is not None:
        tier, calibration, digest = a2_binding
        # Four explicit Standalone lanes must run in one GPU owner, unlike the ordinary four-copy test.
        require_processor_ids = (approved.version == "0.0.5" and receipt.get("format") == "Standalone"
                                 and receipt["instance_count"] == 4)
        identity = _verify_a2_receipt(receipt, tier, require_processor_ids=require_processor_ids)
        require(receipt.get("a2_model_variant") == tier
                and receipt.get("a2_calibration_record") == calibration
                and receipt.get("a2_calibration_record_sha256") == digest
                and receipt.get("model_sha256") == A2_MODEL_SHA256
                and receipt.get("a2_model_id") == identity.model_id == A2_MODEL_IDS[tier],
                "A2 model is not bound to the requested reference child and calibration")
        pdc = receipt.get("reported_pdc_samples")
        require(type(pdc) is int and pdc == A2_TOTAL_PDC[receipt["sample_rate"]],
                "incorrect or missing A2 total host PDC")
        require(digest_value(receipt.get("rendered_output_sha256"), "A2 rendered output") != "0" * 64,
                "expected nonzero A2 rendered output")
        live_a2_capture.check_receipt_fields(receipt)
    else:
        require("a2_capture" not in item and "a2_capture_sha256" not in item,
                "capture requires an explicit A2 tier")
    replay_required = a2_binding is not None and approved.version == "0.0.5"
    if not replay_required:
        require(not {"a2_replay_sha256", "a2_raw_lane_sha256"}.intersection(receipt),
                "raw replay requires a 0.0.5 A2 tier")
    allowed = CELL_INPUTS if replay_required else CAPTURE_INPUTS if a2_binding is not None else ORDINARY_INPUTS
    require(set(item) <= set(allowed),
            "unexpected cell input fields")
    fmt = text_value(receipt.get("format"), "format")
    require(fmt in HOSTS, "unsupported format")
    host_identity = check_host(manifest, receipt, fmt, release_version=approved.version)
    check_installed(approved, manifest, receipt, fmt)
    check_signin(approved, manifest, item["manifest_sha256"], receipt, pinned("signin_record"),
                 item["signin_record_sha256"], fmt)
    if a2_binding is not None:
        live_a2_capture.verify(pinned("a2_capture"), receipt, require_processor_ids=require_processor_ids)
    replay = (live_a2_replay.verify(receipt, item, read_json=read_json, read_regular_file=read_regular_file,
                                    expected_source_sha=PINNED_FIXTURE_SHA256)
              if replay_required else {})
    return {
        **replay,
        "mechanical_schema_check": "passed",
        "manifest_sha256": item["manifest_sha256"], "receipt_sha256": item["receipt_sha256"],
        "signin_record_sha256": item["signin_record_sha256"],
        **({"a2_capture_sha256": item["a2_capture_sha256"]} if a2_binding is not None else {}),
        **({"status_screenshot_sha256": sorted(screenshots), "tier_screenshot_sha256": sorted(buttons),
           "live_capture_sha256": sorted(recorded), "cpu_reference_sha256": sorted(references)}
           if screenshots is not None else {}),
        "host": HOSTS[fmt], "host_identity": host_identity, "format": fmt,
        "sample_rate": receipt["sample_rate"], "block_size": receipt["block_size"],
        "instance_count": receipt["instance_count"], "selected_path": selected,
        "realtime_a2_claim": receipt["claims"]["realtime_a2"],
        "bundle_identity": "measured", "module_identity": "measured",
        "process_identity": "declared_receipt_observation",
    }


def verify_collection(approved, entries, *, a2_tier=None, evidence=None):
    """Require every release cell exactly once, independent of supplied matrices."""
    cells = release_cells(approved)
    require(isinstance(entries, list) and len(entries) == len(cells),
            f"expected exactly {len(cells)} release cells")
    binding = _a2_binding(approved, a2_tier, evidence)
    observed, manifests, signins, hosts, results, shown, pressed, taken, offline = set(), {}, {}, {}, [], set(), set(), set(), set()
    raw_pins = set()
    for item in entries:
        result = _verify(approved, object_value(item, "collection entry"), binding)
        pins = result.get("a2_raw_lane_sha256", ())
        require(raw_pins.isdisjoint(pins), "raw A2 lane export reused across cells")
        raw_pins.update(pins)
        fmt, host = result["format"], result["host"]
        require(manifests.setdefault(fmt, result["manifest_sha256"]) == result["manifest_sha256"],
                "multiple inventories for one format")
        require(signins.setdefault(fmt, result["signin_record_sha256"]) == result["signin_record_sha256"],
                "multiple sign-in records for one format")
        require(hosts.setdefault(host, result["host_identity"]) == result["host_identity"],
                "host build changed across formats")
        cell = (fmt, result["sample_rate"], result["block_size"], result["instance_count"])
        require(cell not in observed, "duplicate release cell")
        observed.add(cell)
        if binding is None:
            screenshots = set(result.get("status_screenshot_sha256", ()))
            require(screenshots, "a release cell lacks its A2Lite and A2Full observations")
            buttons = set(result["tier_screenshot_sha256"])
            require(not shown & screenshots, "a status screenshot is copied between release cells")
            # Button crops may look alike in two cells, but never one cell's status image.
            require(not shown & buttons and not pressed & screenshots,
                    "a status screenshot is reused as a tier button")
            # A CPU reference may serve several cells. A recording of the host may not.
            recorded = set(result["live_capture_sha256"])
            references = set(result["cpu_reference_sha256"])
            require(not taken & (recorded | references) and not offline & recorded,
                    "a live recording is reused between release cells")
            taken |= recorded
            offline |= references
            shown |= screenshots
            pressed |= buttons
        results.append(result)
    require(observed == cells, "incomplete release matrix")
    result = {"mechanical_collection_check": "passed", "coverage_count": len(observed), "receipts": results}
    if binding is not None:
        result.update(a2_coverage_check="passed", a2_tier=a2_tier,
                      a2_release_pair=dict(zip(("A2Lite", "A2Full"), approved.a2_release_pair)),
                      a2_calibration_record_sha256=binding[2],
                      a2_model_sha256=A2_MODEL_SHA256, a2_model_id=A2_MODEL_IDS[a2_tier],
                      a2_evidence="live_host_receipts")
    return result


def main(argv=None):
    parser = private.EvidenceParser(prog="verify_live_host_receipt.py", description=__doc__, allow_abbrev=False)
    add_release_version(parser)
    parser.add_argument("--installer-receipt", type=Path, required=True)
    parser.add_argument("--installer-receipt-sha256", required=True)
    parser.add_argument("--collection", type=Path)
    parser.add_argument("--collection-sha256")
    parser.add_argument("--a2-tier", choices=tuple(A2_MODEL_IDS))
    parser.add_argument("--a2-calibration-receipt", type=Path)
    parser.add_argument("--a2-calibration-provider-build")
    parser.add_argument("--a2-timing-manifest", type=Path)
    for key in CELL_INPUTS:
        parser.add_argument("--" + key.replace("_", "-"))
    args = parser.parse_args(argv)
    try:
        approved = read_installer(args.installer_receipt, args.installer_receipt_sha256,
                                  release_version=args.release_version)
        item = {key: getattr(args, key) for key in CELL_INPUTS if getattr(args, key) is not None}
        evidence = args if any(value is not None for value in (
            args.a2_calibration_receipt, args.a2_calibration_provider_build, args.a2_timing_manifest)) else None
        if args.collection is not None:
            require(not item, "cannot mix collection and single-cell options")
            pin = digest_value(args.collection_sha256, "collection SHA-256")
            entries = read_json(args.collection, pin, role="collection")
            result = verify_collection(approved, entries, a2_tier=args.a2_tier, evidence=evidence)
            result["collection_sha256"] = pin
        else:
            require(args.collection_sha256 is None, "a collection pin requires --collection")
            result = verify(approved, item, a2_tier=args.a2_tier, evidence=evidence)
        result.update(installer_receipt_sha256=args.installer_receipt_sha256, package_sha256=approved.package_sha256)
    except EVIDENCE_ERRORS as error:
        sys.exit(f"FAIL: {evidence_error(error)}")
    print(json.dumps(result, sort_keys=True))


if __name__ == "__main__":
    main()
