"""Stage the four independently pinned Standalone raw exports for receipt replay.

Copy verification only. Full receipt replay remains mandatory.
"""
from contextlib import ExitStack, contextmanager, suppress
from functools import partial
import hashlib
import json
import os
from pathlib import Path
import secrets
import stat
import sys

import live_a2_evidence as private
from live_a2_replay import RAW_FILENAME
from live_receipt_schema import require
from stage_a2_calibration import DIRECTORY_FLAGS, check_exact_name, open_directory
from verify_lane_evidence import BLOCK_SIZES, CALLBACK_CAPACITY, LANES, SCHEMA, _evidence_json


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


def identity(info):
    return (info.st_dev, info.st_ino, info.st_size, info.st_mtime_ns, info.st_ctime_ns, info.st_nlink)


def entry(parent, name):
    return identity(os.stat(name, dir_fd=parent, follow_symlinks=False))


def require_separate(source_fd, parent_fd):
    """Compare opened directories, including ancestors reached by APFS aliases."""
    original = os.fstat(source_fd)
    current = os.dup(parent_fd)
    try:
        while True:
            here = os.fstat(current)
            require(not os.path.samestat(original, here), "use a separate destination")
            ancestor = os.open("..", DIRECTORY_FLAGS, dir_fd=current)
            os.close(current)
            current = ancestor
            if os.path.samestat(here, os.fstat(current)):
                break
    finally:
        os.close(current)


def write_new(parent, name, data):
    """Publish only a synced file. linkat fails even for a late destination."""
    temporary = ".stage-" + secrets.token_hex(16)
    flags = os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW
    fd = os.open(temporary, flags, 0o600, dir_fd=parent)
    try:
        try:
            with os.fdopen(fd, "wb", closefd=False) as output:
                require(output.write(data) == len(data), "short staging write")
                output.flush()
                os.fsync(fd)
            require(entry(parent, temporary) == identity(os.fstat(fd)), "temporary file changed")
            os.link(temporary, name, src_dir_fd=parent, dst_dir_fd=parent, follow_symlinks=False)
        finally:
            os.unlink(temporary, dir_fd=parent)
        os.fsync(parent)
        saved = identity(os.fstat(fd))
        require(saved[-1] == 1 and entry(parent, name) == saved, "staged file changed")
        return saved
    finally:
        os.close(fd)


def fields(record, **expected):
    require(type(record) is dict and all(type(record.get(key)) is type(value) and record[key] == value
                                        for key, value in expected.items()), "inconsistent quad export")


def identifier(value):
    require(type(value) is int and 0 < value <= (1 << 32) - 1, "invalid quad identifier")
    return value


RAW_NAMES = tuple(f"lane-{i}-raw-a2.json" for i in range(LANES))


def inventory(directory):
    names = {name for name in os.listdir(directory) if "raw" in name.casefold()}
    require(names == set(RAW_NAMES), "unexpected raw export inventory")
    return {name: entry(directory, name) for name in ("lane-evidence.json", *RAW_NAMES)}


def read_originals(source, manifest_pin, pins):
    require(len(pins) == LANES and len(set(pins)) == LANES, "expected four distinct raw pins")
    manifest_bytes = read_exact_file(source / "lane-evidence.json", private.REPLAY_LIMIT, "quad manifest")
    require(digest(manifest_bytes) == manifest_pin, "quad manifest digest mismatch")
    manifest = _evidence_json(manifest_bytes)
    fields(manifest, schema=SCHEMA, complete=True, recorder_valid=True, windows_aligned=True,
           incomplete_reasons=[], heard_lane_index=0, launch_heard_lane_index=0,
           heard_lane_fixed=True, observed_heard_lane_mask=1)
    rate, block = manifest.get("sample_rate"), manifest.get("block_size")
    require(type(rate) is int and rate in CALLBACK_CAPACITY and type(block) is int and block in BLOCK_SIZES,
            "invalid recorder format")
    count = CALLBACK_CAPACITY[rate]
    bounds = dict(frames=count * block, first_outer_index=0, last_outer_index=count - 1)
    fields(manifest, callback_count=count, **bounds)
    process = identifier(manifest.get("process_id"))
    first, last = manifest.get("first_cycle_ns"), manifest.get("last_cycle_ns")
    require(type(first) is int and type(last) is int and 0 < first <= last < 1 << 64,
            "invalid cycle boundaries")
    window = f"w-{process}-{rate}-{first}-{last}"
    fields(manifest, window_id=window)
    lanes = manifest.get("lanes")
    require(type(lanes) is list and len(lanes) == LANES, "expected four lanes")

    originals = []
    processors = set()
    for index, (lane, pin) in enumerate(zip(lanes, pins, strict=True)):
        fields(lane, index=index, process_id=process, single_rig=True, window_callbacks=count,
               window_target=count, window_id=window, channels=2, **bounds)
        processor = identifier(lane.get("processor_id"))
        require(processor not in processors, "duplicate quad processor")
        processors.add(processor)
        data = read_exact_file(source / RAW_NAMES[index], private.RAW_LIMIT, f"raw lane {index}")
        require(digest(data) == pin, f"raw lane {index} digest mismatch")
        raw = _evidence_json(data)
        fields(raw, schema="tone3000.raw-a2-capture.v1", process_id=process, instance_id=processor,
               sample_rate=rate, block_size=block, callback_count=count, target_count=count, single_rig=True)
        require(type(raw.get("callbacks")) is list and len(raw["callbacks"]) == count, "partial raw lane")
        originals.append(data)
    return originals


def discard_report(output, saved):
    # Never unlink a replacement that belongs to another writer.
    with suppress(FileNotFoundError):
        if entry(output, "staging.json") == saved:
            os.unlink("staging.json", dir_fd=output)
            os.fsync(output)


def stage(source, destination, manifest_pin, pins):
    """Keep the native files intact. Only a successful invocation authorizes use of its report."""
    private.physical(source, "quad source")
    private.physical(destination.parent, "staging parent")
    with open_directory(source) as inputs, open_directory(destination.parent) as parent:
        require_separate(inputs, parent)
        original_entries = inventory(inputs)
        originals = read_originals(source, manifest_pin, pins)
        require(original_entries == inventory(inputs), "quad source changed")
        report = {"manifest_sha256": manifest_pin, "lanes": []}
        with new_directory(parent, destination.name) as output, ExitStack() as cleanup, ExitStack() as stack:
            os.fsync(parent)
            copies = []
            for index, original in enumerate(originals):
                lane_fd = stack.enter_context(new_directory(output, f"lane-{index}"))
                saved = write_new(lane_fd, RAW_FILENAME, original)
                copies.append((lane_fd, saved))
                relative = f"lane-{index}/{RAW_FILENAME}"
                copy = read_exact_file(destination / relative, private.RAW_LIMIT, f"staged lane {index}")
                source_sha, copy_sha = digest(original), digest(copy)
                require(copy_sha == source_sha, f"staged lane {index} digest mismatch")
                report["lanes"].append({"index": index, "source": RAW_NAMES[index],
                                        "source_sha256": source_sha, "copy": relative, "copy_sha256": copy_sha})
            encoded = (json.dumps(report, indent=2, sort_keys=True) + "\n").encode()
            saved_report = write_new(output, "staging.json", encoded)
            cleanup.callback(discard_report, output, saved_report)
            require(read_exact_file(destination / "staging.json", private.REPLAY_LIMIT, "staging report") == encoded,
                    "staging report mismatch")
            require(entry(output, "staging.json") == saved_report, "staging report changed")
            require(original_entries == inventory(inputs), "quad source changed")
            for lane_fd, saved in copies:
                require(entry(lane_fd, RAW_FILENAME) == saved, "staged lane changed")
            stack.close()  # Verify that every lane directory is still bound to its original name.
            require(os.path.samestat(os.fstat(inputs), source.lstat()) and
                    os.path.samestat(os.fstat(output), destination.lstat()), "staging root changed")
            cleanup.pop_all()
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
