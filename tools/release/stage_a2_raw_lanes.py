"""Stage the four independently pinned Standalone raw exports for receipt replay.

Copy verification only. Full receipt replay remains mandatory.
"""
from contextlib import ExitStack, contextmanager, suppress
import ctypes
import hashlib
import json
import os
from pathlib import Path
import secrets
import shutil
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


RAW_NAMES = tuple(f"lane-{i}-raw-a2.json" for i in range(LANES))
MAX_ENTRIES = 64  # The native export has 26 files. Bound unrelated directory entries too.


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
                self.files[item.name] = identity(item.stat(follow_symlinks=False))
        require({name for name in self.files if "raw" in name.casefold()} == set(RAW_NAMES),
                "unexpected raw export inventory")

    def read(self, name, limit):
        require(name in self.files, "missing quad evidence")
        return read_at(self.fd, name, self.files[name], limit)

    def check(self):
        require(identity(os.fstat(self.fd)) == self.root and
                all(entry(self.fd, name) == saved for name, saved in self.files.items()),
                "source inventory changed")

    def check_manifest(self, manifest_pin):
        data = self.read("lane-evidence.json", private.REPLAY_LIMIT)
        require(digest(data) == manifest_pin, "quad manifest digest mismatch")
        manifest = checker._evidence_json(data)
        lanes = manifest.get("lanes") if isinstance(manifest, dict) else None
        require(isinstance(lanes, list) and len(lanes) == LANES, "expected four manifest lanes")
        for index, lane in enumerate(lanes):
            require(isinstance(lane, dict) and type(lane.get("index")) is int and lane["index"] == index,
                    "unexpected manifest lane order")


def write_new(parent, name, data):
    flags = os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW
    fd = os.open(name, flags, 0o600, dir_fd=parent)
    try:
        with os.fdopen(fd, "wb", closefd=False) as output:
            require(output.write(data) == len(data), "short staging write")
            output.flush()
            os.fsync(fd)
        return identity(os.fstat(fd))
    finally:
        os.close(fd)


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
    fd = os.open(hidden, DIRECTORY_FLAGS, dir_fd=parent)
    try:
        initial = os.fstat(fd)
        require(os.path.samestat(initial, os.stat(hidden, dir_fd=parent, follow_symlinks=False)) and
                initial.st_uid == os.geteuid() and stat.S_IMODE(initial.st_mode) == 0o700,
                "expected a private transaction")
        yield fd
        require(os.path.samestat(initial, os.stat(hidden, dir_fd=parent, follow_symlinks=False)),
                "transaction directory changed")
        publish(parent, hidden, name)
        os.fsync(parent)
    except BaseException:
        # The name disappears on commit. Never clean up a substituted directory.
        with suppress(FileNotFoundError):
            if os.path.samestat(os.fstat(fd), os.stat(hidden, dir_fd=parent, follow_symlinks=False)):
                shutil.rmtree(hidden, dir_fd=parent)
        raise
    finally:
        os.close(fd)


def stage(source, destination, manifest_pin, pins):
    private.physical(source, "quad source")
    private.physical(destination.parent, "staging parent")
    require(len(pins) == LANES and len(set(pins)) == LANES, "expected four distinct raw pins")
    with open_directory(source) as inputs, open_directory(destination.parent) as parent:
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
        with transaction(parent, destination.name) as output, ExitStack() as directories:
            copies = []
            for index, (name, pin) in enumerate(zip(RAW_NAMES, pins, strict=True)):
                original = export.read(name, private.RAW_LIMIT)
                source_sha = digest(original)
                require(source_sha == pin, "raw lane digest mismatch")
                lane = directories.enter_context(new_directory(output, f"lane-{index}"))
                saved = write_new(lane, RAW_FILENAME, original)
                copies.append((lane, saved))
                copy = read_at(lane, RAW_FILENAME, saved, private.RAW_LIMIT)
                copy_sha = digest(copy)
                require(copy_sha == source_sha, "staged lane digest mismatch")
                checker._evidence_json(copy)
                os.fsync(lane)
                report["lanes"].append({"index": index, "source": name, "source_sha256": source_sha,
                                        "copy": f"lane-{index}/{RAW_FILENAME}", "copy_sha256": copy_sha})

            encoded = (json.dumps(report, indent=2, sort_keys=True) + "\n").encode()
            saved_report = write_new(output, "staging.json", encoded)
            require(read_at(output, "staging.json", saved_report, private.REPLAY_LIMIT) == encoded,
                    "staging report mismatch")
            os.fsync(output)
            export.check()
            require(entry(output, "staging.json") == saved_report, "staging report changed")
            for lane, saved in copies:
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
