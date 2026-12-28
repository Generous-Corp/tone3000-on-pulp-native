"""Link the approved timing observations to the executable in each product."""
import hashlib
import json
from pathlib import Path

from a2_measured_timing import measured_header, timing_link_blob
from stage_a2_calibration import SHA256, open_directory, open_file, require
from stage_a2_timing import MAX_MANIFEST, executable_identity, timing_identity


def add_arguments(parser):
    parser.add_argument("--a2-timing-manifest", type=Path, help="absolute path of the approved measurements")
    parser.add_argument("--a2-timing-manifest-sha256", help="independent SHA-256 of the timing manifest")


def approved_timing(args, calibrated):
    candidate = getattr(args, "a2_timing_manifest", None)
    pin = getattr(args, "a2_timing_manifest_sha256", None)
    if not calibrated:
        require(candidate is None and pin is None, "A2 timing requires a calibrated build")
        return None
    require(candidate is not None and isinstance(pin, str) and SHA256.fullmatch(pin)
            and pin != "0" * 64, "A2 calibration requires an independently approved timing manifest")
    name = Path(candidate)
    require(name.is_absolute() and name.name not in ("", ".", ".."), "expected absolute A2 timing path")
    with open_directory(name.parent) as parent, open_file(parent, name.name) as (source, info):
        require(info.st_nlink == 1 and 0 < info.st_size <= MAX_MANIFEST, "invalid A2 timing file")
        raw = source.read(info.st_size + 1)
    require(len(raw) == info.st_size and hashlib.sha256(raw).hexdigest() == pin,
            "A2 timing manifest SHA-256 mismatch")
    return raw


def verify_linked_table(binary, timing, calibration_hash, sdk, provider, pins, records, pulp, dawn):
    # Always regenerate from the actual payload, even on the signed package.
    # The approved receipt and per-product images cannot supply new pins.
    table = measured_header(timing, pins, records, sdk, provider)
    for raw in records.values():
        revision = json.loads(raw)["sdk"]
        require(revision["revision"] == pulp and revision["dawn_revision"] == dawn,
                "A2 calibration does not match the Pulp and Dawn revisions")
    expected = timing_identity(calibration_hash, hashlib.sha256(timing).hexdigest(), table)
    linked = timing_link_blob(timing, records, sdk, provider, calibration_hash,
                              hashlib.sha256(timing).hexdigest(), expected)
    with open_directory(binary.parent) as directory, open_file(directory, binary.name) as (source, info):
        require(info.st_nlink == 1 and info.st_size > 0, "invalid A2 product executable")
        executable_identity(source, expected, linked=linked)
