"""Reproduce the pinned v1 capture from independently retained raw observations."""
from __future__ import annotations

import hashlib
from pathlib import Path
from types import ModuleType

import live_a2_evidence as private
from stage_a2_calibration import check_exact_name
from live_receipt_schema import digest_value, object_value, require, text_value

SCHEMA = "tone3000.live-a2-replay.v1"
PRODUCER_SHA256 = "3903b69242d44ae3c178b091eb8eaa918c53a1a641dbcccda9a03816d7cb5fee"
TOOLS = Path(__file__).resolve().parent
RAW_FILENAME = "raw.json"
INPUTS = ("observed_cell", "audio_map", "schedule", "source_trace")


def checked_source(read_regular_file):
    # Never resolve code from the supplied evidence or use a cached .pyc.
    # Compile precisely the bytes checked against the release-controlled pin.
    path = TOOLS / "produce_live_a2_capture.py"
    source = private.bounded(path, private.CODE_LIMIT, "release producer", reader=read_regular_file)
    require(hashlib.sha256(source).hexdigest() == PRODUCER_SHA256, "release A2 producer SHA-256 mismatch")
    return path, source


def load_producer(read_regular_file):
    path, source = checked_source(read_regular_file)
    module = ModuleType("produce_live_a2_capture")
    module.__file__ = str(path)
    exec(compile(source, str(path), "exec", dont_inherit=True), module.__dict__)
    return module


def _file(ref, label):
    require(set(object_value(ref, label)) == {"path", "sha256"}, f"expected {label} path and SHA-256")
    path = Path(text_value(ref["path"], label))
    pin = digest_value(ref["sha256"], label)
    require(pin != "0" * 64, f"expected a pinned {label}")
    private.physical(path, label)
    return path, pin


def verify(receipt, item, *, read_json, read_regular_file, expected_source_sha):
    """The pinned receipt and the separately pinned replay manifest must agree."""
    pins = receipt.get("a2_raw_lane_sha256")
    require(type(pins) is list and len(pins) == receipt["instance_count"],
            "missing or incomplete A2 raw lane pins")
    for pin in pins:
        require(digest_value(pin, "raw lane SHA-256") != "0" * 64, "empty A2 raw lane pin")
    require(len(set(pins)) == len(pins), "reused A2 raw lane pin")
    manifest_path, manifest_pin = _file(
        {"path": item.get("a2_replay"), "sha256": item.get("a2_replay_sha256")}, "a2_replay")
    require(receipt.get("a2_replay_sha256") == manifest_pin, "A2 replay pin differs from receipt")
    manifest = object_value(read_json(manifest_path, manifest_pin, role="A2 replay",
                                      limit=private.REPLAY_LIMIT), "A2 replay")
    fields = {"schema", "producer_sha256", "raw_lanes", *INPUTS}
    quad = receipt["format"] == "Standalone" and receipt["instance_count"] == 4
    derived = quad and receipt["sample_rate"] != 48000
    if quad:
        fields.update(("quad_evidence", "fixture_source"))
    if derived:
        fields.update(("fixture_record", "fixture_derived_dir"))
    require(set(manifest) == fields and manifest["schema"] == SCHEMA, "incorrect A2 replay fields or schema")
    require(manifest["producer_sha256"] == PRODUCER_SHA256, "unreviewed A2 producer pin")
    lanes = manifest["raw_lanes"]
    require(type(lanes) is list and len(lanes) == len(pins), "incorrect A2 raw lane count")
    raws = []
    paths = set()
    for index, (ref, expected) in enumerate(zip(lanes, pins, strict=True)):
        path, pin = _file(ref, f"raw lane {index}")
        require(path.name == RAW_FILENAME, f"raw lane {index} requires {RAW_FILENAME}")
        require(pin == expected and path not in paths, f"raw lane {index} pin or path mismatch")
        paths.add(path)
        # A canonical reference can open a differently cased entry on APFS.
        # Check the stored basename on the same descriptor that supplies the bytes.
        raws.append(read_json(path, pin, role=f"raw lane {index}", limit=private.RAW_LIMIT,
                              check_opened=check_exact_name))

    inputs = {key: read_json(*_file(manifest[key], key), role=key) for key in INPUTS}
    options = {}
    if quad:
        path, pin = _file(manifest["quad_evidence"], "quad evidence")
        require(path.name == "lane-evidence.json", "expected lane-evidence.json")
        source, source_pin = _file(manifest["fixture_source"], "fixture source")
        require(source_pin == receipt["fixture_sha256"], "A2 fixture source pin mismatch")
        options.update(quad=read_json(path, pin, role="quad evidence", limit=private.REPLAY_LIMIT),
                       quad_root=path.parent, fixture_source=source)
        if derived:
            record, record_pin = _file(manifest["fixture_record"], "fixture record")
            folder = Path(text_value(manifest["fixture_derived_dir"], "derived fixture directory"))
            require(private.physical(folder, "derived fixture directory").is_dir(),
                    "expected a physical derived fixture directory")
            options.update(fixture_record=record, fixture_record_sha=record_pin, fixture_derived_dir=folder)

    producer = load_producer(read_regular_file)
    try:
        rebuilt = producer.produce(receipt, inputs["observed_cell"], raws, inputs["schedule"],
                                   inputs["source_trace"], inputs["audio_map"],
                                   manifest["source_trace"]["sha256"], TOOLS,
                                   expected_source_sha=expected_source_sha, **options)
    except (ImportError, IndexError, StopIteration, OSError):
        raise ValueError("invalid A2 replay evidence") from None
    # The caller already read and hashed the capture. Never reopen it here.
    require(hashlib.sha256(rebuilt).hexdigest() == item["a2_capture_sha256"],
            "A2 producer replay differs from the pinned capture bytes")
    return {"a2_raw_lane_sha256": pins, "a2_replay_sha256": manifest_pin,
            "a2_producer_sha256": PRODUCER_SHA256}
