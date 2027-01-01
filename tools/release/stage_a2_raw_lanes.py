"""Stage the four independently pinned Standalone raw exports for receipt replay.

Copy verification only. Full receipt replay remains mandatory.
"""
from contextlib import contextmanager, suppress
import ctypes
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
import verify_lane_evidence as checker
from verify_lane_evidence import LANES


def digest(data):
    return hashlib.sha256(data).hexdigest()


def check_roots(source, parent):
    # A macOS rename binds names. The operator must exclude concurrent
    # writers under the same uid, including during cleanup and publication.
    inputs, output = os.fstat(source), os.fstat(parent)
    require(inputs.st_uid == os.geteuid() and (inputs.st_mode & 0o022) == 0,
            "expected an operator-owned source without group or other writes")
    require(output.st_uid == os.geteuid() and stat.S_IMODE(output.st_mode) == 0o700,
            "expected a private staging parent")


def new_directory(parent, name, created):
    os.mkdir(name, 0o700, dir_fd=parent)
    fd = os.open(name, DIRECTORY_FLAGS, dir_fd=parent)
    created.append((parent, name, fd))
    info = os.fstat(fd)
    require(info.st_uid == os.geteuid() and stat.S_IMODE(info.st_mode) == 0o700,
            "expected a private staging directory")
    return fd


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


RAW_NAMES = tuple(f"lane-{i}-raw-a2.json" for i in range(LANES))
MANIFEST = "lane-evidence.json"
ENTRY_LOG = "callback-entry.jsonl"


def lane_files(index):
    return {
        "callbacks_file": f"lane-{index}-callbacks.jsonl",
        "input_wav_file": f"lane-{index}-input.wav",
        "output_wav_file": f"lane-{index}-output.wav",
        "input_f32le_file": f"lane-{index}-input.f32le",
        "output_f32le_file": f"lane-{index}-output.f32le",
    }


LANE_FILES = tuple(lane_files(i) for i in range(LANES))
EXPORT_NAMES = {MANIFEST, ENTRY_LOG, *RAW_NAMES} | {name for files in LANE_FILES for name in files.values()}
MAX_ENTRIES = len(EXPORT_NAMES)


def read_at(parent, name, expected, limit):
    """Read a bounded regular file only through the descriptor that matched inventory."""
    fd = os.open(name, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK, dir_fd=parent)
    try:
        info = os.fstat(fd)
        require(stat.S_ISREG(info.st_mode) and info.st_nlink == 1 and identity(info) == expected,
                "evidence file replaced")
        check_exact_name(fd, name)
        data = checker.read_exact_bounded(fd, limit, "quad evidence", minimum=1)
        require(identity(os.fstat(fd)) == expected and entry(parent, name) == expected,
                "evidence changed during read")
        return data
    finally:
        os.close(fd)


class Export:
    def __init__(self, fd):
        self.fd = fd
        self.root = identity(os.fstat(fd))
        self.files = {}
        with os.scandir(fd) as entries:
            for i, item in enumerate(entries):
                require(i < MAX_ENTRIES, "too many export entries")
                info = item.stat(follow_symlinks=False)
                require(stat.S_ISREG(info.st_mode) and info.st_nlink == 1, "expected a regular export file")
                self.files[item.name] = identity(info)
        require(self.files.keys() == EXPORT_NAMES, "unexpected export inventory")

    def read(self, name, limit):
        require(name in self.files, "missing quad evidence")
        return read_at(self.fd, name, self.files[name], limit)

    def check(self):
        require(identity(os.fstat(self.fd)) == self.root and
                all(entry(self.fd, name) == saved for name, saved in self.files.items()),
                "source inventory changed")

    def check_manifest(self, manifest_pin):
        data = self.read(MANIFEST, private.REPLAY_LIMIT)
        require(digest(data) == manifest_pin, "quad manifest digest mismatch")
        manifest = checker._evidence_json(data)
        lanes = manifest.get("lanes") if isinstance(manifest, dict) else None
        require(isinstance(lanes, list) and len(lanes) == LANES, "expected four manifest lanes")
        outputs = [files["output_f32le_file"] for files in LANE_FILES]
        require(manifest.get("callback_entry_file") == ENTRY_LOG and
                manifest.get("heard_output_f32le_file") in outputs, "unexpected manifest filename")
        for index, lane in enumerate(lanes):
            require(isinstance(lane, dict) and type(lane.get("index")) is int and lane["index"] == index,
                    "unexpected manifest lane order")
            require(all(lane.get(key) == name for key, name in LANE_FILES[index].items()),
                    "unexpected lane filename")


def write_new(parent, name, data, created):
    flags = os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW
    fd = os.open(name, flags, 0o600, dir_fd=parent)
    created.append((parent, name, fd))
    with os.fdopen(fd, "wb", closefd=False) as output:
        require(output.write(data) == len(data), "short staging write")
        output.flush()
        os.fsync(fd)
    return identity(os.fstat(fd))


def still_named(parent, name, fd):
    return os.path.samestat(os.fstat(fd), os.stat(name, dir_fd=parent, follow_symlinks=False))


def cleanup(parent, hidden, fd, created):
    # A completed rename must survive a subsequent failure. Never walk a
    # replacement tree or remove an entry just because its name is familiar.
    with suppress(FileNotFoundError):
        if not still_named(parent, hidden, fd):
            return
        for directory, name, child in reversed(created):
            with suppress(OSError):
                if still_named(directory, name, child):
                    if stat.S_ISDIR(os.fstat(child).st_mode):
                        os.rmdir(name, dir_fd=directory)
                    else:
                        os.unlink(name, dir_fd=directory)
        if still_named(parent, hidden, fd):
            os.rmdir(hidden, dir_fd=parent)


def publish(parent, hidden, name):
    # Darwin's descriptor-relative renamex_np. RENAME_EXCL also refuses a
    # concurrently created empty directory. Never fall back to os.replace.
    rename = ctypes.CDLL(None, use_errno=True).renameatx_np
    if rename(parent, os.fsencode(hidden), parent, os.fsencode(name), 0x04):
        error = ctypes.get_errno()
        raise OSError(error, os.strerror(error))


@contextmanager
def transaction(parent, name):
    require(sys.platform == "darwin" and name not in ("", ".", ".."), "expected a macOS destination")
    require(b"\x00" not in os.fsencode(name), "invalid destination name")
    hidden = ".stage-" + secrets.token_hex(16)
    os.mkdir(hidden, 0o700, dir_fd=parent)
    # Hold the directory across both the first pathname check and cleanup.
    # An I/O failure on that check must not strand an empty transaction.
    created = []
    fd = os.open(hidden, DIRECTORY_FLAGS, dir_fd=parent)
    try:
        initial = os.fstat(fd)
        require(os.path.samestat(initial, os.stat(hidden, dir_fd=parent, follow_symlinks=False)) and
                initial.st_uid == os.geteuid() and stat.S_IMODE(initial.st_mode) == 0o700,
                "expected a private transaction")
        with os.scandir(fd) as entries:
            require(next(entries, None) is None, "expected an empty transaction")
        yield fd, created
        require(os.path.samestat(initial, os.stat(hidden, dir_fd=parent, follow_symlinks=False)),
                "transaction directory changed")
        publish(parent, hidden, name)
        published = os.open(name, DIRECTORY_FLAGS, dir_fd=parent)
        try:
            require(os.path.samestat(os.fstat(fd), os.fstat(published)), "published directory changed")
        finally:
            os.close(published)
        os.fsync(parent)
    except BaseException:
        cleanup(parent, hidden, fd, created)
        raise
    finally:
        for _, _, child in reversed(created):
            os.close(child)
        os.close(fd)


def stage(source, destination, manifest_pin, pins):
    private.physical(source, "quad source")
    private.physical(destination.parent, "staging parent")
    require(len(pins) == LANES and len(set(pins)) == LANES, "expected four distinct raw pins")
    with open_directory(source) as inputs, open_directory(destination.parent) as parent:
        check_roots(inputs, parent)
        require_separate(inputs, parent)
        export = Export(inputs)
        export.check_manifest(manifest_pin)
        report = {
            "scope": "copy_only",
            "notice": ("Staging does not qualify a capture. The staged set must pass receipt replay. "
                       "Intake never accepts this report as evidence."),
            "manifest_sha256": manifest_pin,
            "lanes": [],
        }
        with transaction(parent, destination.name) as (output, created):
            copies = []
            for index, (name, pin) in enumerate(zip(RAW_NAMES, pins, strict=True)):
                original = export.read(name, private.RAW_LIMIT)
                source_sha = digest(original)
                require(source_sha == pin, "raw lane digest mismatch")
                lane = new_directory(output, f"lane-{index}", created)
                saved = write_new(lane, RAW_FILENAME, original, created)
                copies.append((lane, saved))
                copy = read_at(lane, RAW_FILENAME, saved, private.RAW_LIMIT)
                copy_sha = digest(copy)
                require(copy_sha == source_sha, "staged lane digest mismatch")
                checker._evidence_json(copy)
                os.fsync(lane)
                report["lanes"].append({"index": index, "source": name, "source_sha256": source_sha,
                                        "copy": f"lane-{index}/{RAW_FILENAME}", "copy_sha256": copy_sha})

            encoded = (json.dumps(report, indent=2, sort_keys=True) + "\n").encode()
            saved_report = write_new(output, "staging.json", encoded, created)
            require(read_at(output, "staging.json", saved_report, private.REPLAY_LIMIT) == encoded,
                    "staging report mismatch")
            os.fsync(output)
            check_roots(inputs, parent)
            export.check()
            require(entry(output, "staging.json") == saved_report, "staging report changed")
            for index, (lane, saved) in enumerate(copies):
                require(still_named(output, f"lane-{index}", lane), "staged directory changed")
                require(entry(lane, RAW_FILENAME) == saved, "staged lane changed")
            require(os.path.samestat(os.fstat(inputs), source.lstat()) and
                    os.path.samestat(os.fstat(parent), destination.parent.lstat()), "staging root changed")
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
    except (OSError, ValueError, KeyError, IndexError, TypeError, OverflowError, RecursionError):
        sys.exit("refused: invalid or unavailable quad staging evidence")
    print(f"staging.json SHA-256 {pin}")


if __name__ == "__main__":
    main()
