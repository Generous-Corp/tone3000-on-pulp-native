"""Stage the four independently pinned Standalone raw exports for receipt replay.

Copy verification only. Full receipt replay remains mandatory.
"""
from contextlib import contextmanager
from functools import partial
import hashlib
import json
import os
from pathlib import Path
import stat
import sys

import live_a2_evidence as private
from live_a2_replay import RAW_FILENAME
from live_receipt_schema import require
from stage_a2_calibration import DIRECTORY_FLAGS, check_exact_name, open_directory
from verify_lane_evidence import LANES, SCHEMA, _evidence_json


def read_exact_file(path, limit, role):
    reader = partial(private.read_regular_file, check_opened=check_exact_name)
    return private.bounded(path, limit, role, reader=reader)


def digest(data):
    return hashlib.sha256(data).hexdigest()


@contextmanager
def new_directory(parent, name):
    require(name not in ("", ".", ".."), "missing staging directory name")
    os.mkdir(name, 0o700, dir_fd=parent)
    fd = os.open(name, DIRECTORY_FLAGS, dir_fd=parent)
    try:
        info = os.fstat(fd)
        require(info.st_uid == os.geteuid() and stat.S_IMODE(info.st_mode) == 0o700,
                "expected a private staging directory")
        yield fd
        require(os.path.samestat(info, os.stat(name, dir_fd=parent, follow_symlinks=False)),
                "staging directory changed")
    finally:
        os.close(fd)


def write_new(parent, name, data):
    flags = os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW
    with os.fdopen(os.open(name, flags, 0o600, dir_fd=parent), "wb") as output:
        output.write(data)


def stage(source, destination, manifest_pin, pins):
    """Keep the native files intact. A failed run leaves its private directory unused."""
    private.physical(source, "quad source")
    private.physical(destination.parent, "staging parent")
    require(destination.is_absolute() and source not in destination.parents, "use a separate destination")
    require(len(pins) == LANES and len(set(pins)) == LANES, "expected four distinct raw pins")
    manifest_bytes = read_exact_file(source / "lane-evidence.json", private.REPLAY_LIMIT, "quad manifest")
    require(digest(manifest_bytes) == manifest_pin, "quad manifest digest mismatch")
    manifest = _evidence_json(manifest_bytes)
    require(isinstance(manifest, dict) and manifest.get("schema") == SCHEMA and
            manifest.get("complete") is True and manifest.get("heard_lane_index") == 0 and
            type(manifest.get("heard_lane_index")) is int, "expected a complete lane-zero manifest")
    lanes = manifest.get("lanes")
    require(type(lanes) is list and len(lanes) == LANES, "expected four lanes")

    originals = []
    for index, (lane, pin) in enumerate(zip(lanes, pins, strict=True)):
        data = read_exact_file(source / f"lane-{index}-raw-a2.json", private.RAW_LIMIT, f"raw lane {index}")
        require(digest(data) == pin, f"raw lane {index} digest mismatch")
        raw = _evidence_json(data)
        require(isinstance(lane, dict) and isinstance(raw, dict) and
                raw.get("schema") == "tone3000.raw-a2-capture.v1" and
                type(lane.get("index")) is int and lane["index"] == index,
                "unexpected raw lane identity")
        for field, expected in (("process_id", manifest.get("process_id")),
                                ("instance_id", lane.get("processor_id")),
                                ("callback_count", manifest.get("callback_count")),
                                ("target_count", manifest.get("callback_count"))):
            require(type(expected) is int and expected > 0 and type(raw.get(field)) is int and
                    raw[field] == expected, "raw lane differs from manifest")
        require(type(raw.get("callbacks")) is list and len(raw["callbacks"]) == raw["target_count"],
                "partial raw lane")
        originals.append(data)

    report = {"manifest_sha256": manifest_pin, "lanes": []}
    with open_directory(destination.parent) as parent, new_directory(parent, destination.name) as output:
        for index, data in enumerate(originals):
            with new_directory(output, f"lane-{index}") as lane_fd:
                write_new(lane_fd, RAW_FILENAME, data)
        for index, original in enumerate(originals):
            relative = f"lane-{index}/{RAW_FILENAME}"
            copy = read_exact_file(destination / relative, private.RAW_LIMIT, f"staged lane {index}")
            source_sha, copy_sha = digest(original), digest(copy)
            require(copy_sha == source_sha, f"staged lane {index} digest mismatch")
            report["lanes"].append({"index": index, "source": f"lane-{index}-raw-a2.json",
                                    "source_sha256": source_sha, "copy": relative, "copy_sha256": copy_sha})
        encoded = (json.dumps(report, indent=2, sort_keys=True) + "\n").encode()
        write_new(output, "staging.json", encoded)
        require(read_exact_file(destination / "staging.json", private.REPLAY_LIMIT, "staging report") == encoded,
                "staging report mismatch")
    return digest(encoded)


def main(argv=None):
    parser = private.EvidenceParser(prog="stage_a2_raw_lanes.py", description=__doc__, allow_abbrev=False)
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--destination", type=Path, required=True)
    parser.add_argument("--manifest-sha256", required=True)
    parser.add_argument("--raw-sha256", nargs=LANES, required=True)
    args = parser.parse_args(argv)
    try:
        pin = stage(args.source, args.destination, args.manifest_sha256, args.raw_sha256)
    except (OSError, ValueError, RecursionError):
        sys.exit("refused: invalid or unavailable quad staging evidence")
    print(f"staging.json SHA-256 {pin}")


if __name__ == "__main__":
    main()
