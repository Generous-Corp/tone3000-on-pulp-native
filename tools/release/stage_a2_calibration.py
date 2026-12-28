"""Stage opaque, operator-approved A2 calibration bytes for macOS bundles.

The pinned manifest has sdk_version, provider_build, and records fields.
Each record is an object with filename and sha256 fields. Files are exact-name
siblings of the manifest. The approval and payload validation happen upstream.
"""
import argparse
from contextlib import contextmanager
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import sys
import tempfile


MAX_RECORD_BYTES = 64 * 1024 * 1024
DIRECTORY_FLAGS = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW
FILE_FLAGS = os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK
FILENAME = re.compile(r"([A-Za-z]+[0-9]+,[0-9]+)-([0-9]+[A-Z][0-9]+[a-z]?)-(lite|full)\.json")
SHA256 = re.compile(r"[a-f0-9]{64}")
BUILD_ID = re.compile(r"[A-Za-z0-9][A-Za-z0-9._:+-]*")
RESOURCE_NAME = "A2Calibration"
HEADER_NAME = "A2CalibrationApprovals.hpp"


def require(condition, message):
    if not condition:
        raise ValueError(message)


def unique_object(pairs):
    result = {}
    for key, value in pairs:
        require(key not in result, f"duplicate manifest key: {key}")
        result[key] = value
    return result


def parse_pin(filename, digest):
    match = FILENAME.fullmatch(filename) if isinstance(filename, str) else None
    require(match and all(len(field) < 64 for field in match.groups()[:2]),
            f"invalid canonical record filename: {filename!r}")
    require(isinstance(digest, str) and SHA256.fullmatch(digest),
            f"expected lowercase SHA-256 for {filename}")
    return match.groups()


def approval_pins(data, sdk_version, provider_build):
    manifest = json.loads(data.decode("utf-8"), object_pairs_hook=unique_object)
    require(isinstance(manifest, dict) and manifest.keys() == {"sdk_version", "provider_build", "records"},
            "expected sdk_version, provider_build and records in the approval manifest")
    for field, expected in (("sdk_version", sdk_version), ("provider_build", provider_build)):
        require(BUILD_ID.fullmatch(expected) and manifest[field] == expected,
                f"approval manifest does not match the expected {field}")
    records = manifest["records"]
    require(isinstance(records, list) and records, "expected a nonempty list of approved records")

    pins = {}
    names = set()
    tiers = {}
    for record in records:
        require(isinstance(record, dict) and record.keys() == {"filename", "sha256"},
                "expected only filename and sha256 for each approved record")
        filename, digest = record["filename"], record["sha256"]
        model, os_build, tier = parse_pin(filename, digest)
        require(filename.lower() not in names, f"duplicate or case-colliding record: {filename}")
        names.add(filename.lower())
        pins[filename] = digest
        tiers.setdefault((model, os_build), set()).add(tier)
    for (model, os_build), pair in tiers.items():
        require(pair == {"lite", "full"}, f"expected both Lite and Full for {model}-{os_build}")
    return dict(sorted(pins.items()))


@contextmanager
def open_directory(path):
    """Walk only named components, refusing directory symlinks at every depth."""
    components = [""] if str(path) == "/" else str(path).split("/")
    require(components[0] == "" and all(part not in ("", ".", "..") for part in components[1:]),
            f"expected an absolute, unambiguous directory path: {path}")
    fd = os.open("/", DIRECTORY_FLAGS)
    try:
        for component in components[1:]:
            child = os.open(component, DIRECTORY_FLAGS, dir_fd=fd)
            os.close(fd)
            fd = child
        yield fd
    finally:
        os.close(fd)


@contextmanager
def open_file(parent, name):
    with os.fdopen(os.open(name, FILE_FLAGS, dir_fd=parent), "rb") as source:
        info = os.fstat(source.fileno())
        require(stat.S_ISREG(info.st_mode), f"expected a regular file: {name}")
        check_exact_name(source.fileno(), name)
        yield source, info


def check_exact_name(fd, name):
    # On case-insensitive APFS, opening by name alone can accept an alias.
    if sys.platform == "darwin":
        actual = fcntl.fcntl(fd, fcntl.F_GETPATH, bytes(1024)).split(b"\0", 1)[0]
        require(os.path.basename(actual) == os.fsencode(name), f"filename case mismatch: {name}")


def record_digest(source, size, name, copy=None):
    require(0 < size <= MAX_RECORD_BYTES, f"record must be 1 through {MAX_RECORD_BYTES} bytes: {name}")
    digest = hashlib.sha256()
    remaining = size
    while remaining:
        block = source.read(min(remaining, 1024 * 1024))
        require(block, f"record size changed while reading: {name}")
        digest.update(block)
        if copy is not None:
            copy.write(block)
        remaining -= len(block)
    require(not source.read(1), f"record size changed while reading: {name}")
    return digest.hexdigest()


def check_resources(path, pins, *, complete=False, check_hashes=True):
    """Inspect only the dedicated generated calibration directory."""
    try:
        with open_directory(path) as directory:
            check_exact_name(directory, path.name)
            names = set(os.listdir(directory))
            require(names <= pins.keys(), f"unexpected entries in {path}: {sorted(names - pins.keys())}")
            require(not complete or names == pins.keys(), f"missing approved records in {path}")
            for name in sorted(names):
                with open_file(directory, name) as (source, info):
                    if check_hashes:
                        require(record_digest(source, info.st_size, name) == pins[name],
                                f"record SHA-256 mismatch in {path}: {name}")
    except FileNotFoundError:
        # CMake will create absent bundle resources on the first build.
        if complete or os.path.lexists(path):
            raise


def lookup_header(pins):
    entries = "\n".join(f'    {{"{name}", "{digest}"}},' for name, digest in pins.items())
    return f"""#pragma once

#include <array>
#include <string_view>

namespace t3k {{

struct A2CalibrationApproval {{
    std::string_view recordId; // Canonical bundle resource filename.
    std::string_view sha256;   // Lowercase hex SHA-256 of the exact resource bytes.
}};

inline constexpr std::array<A2CalibrationApproval, {len(pins)}> a2CalibrationApprovals{{{{
{entries}
}}}};

}} // namespace t3k
"""


def existing_stage_pins(output):
    resources = output / RESOURCE_NAME
    header = output / HEADER_NAME
    present = [os.path.lexists(path) for path in (resources, header)]
    if not any(present):
        return None
    require(all(present), "generated A2 stage is incomplete")
    with open_directory(output) as directory, open_file(directory, HEADER_NAME) as (source, _):
        try:
            text = source.read().decode("utf-8")
        except UnicodeDecodeError as error:
            raise ValueError("generated A2 lookup header is invalid") from error
    entries = re.findall(r'^    \{"([^\"]+)", "([a-f0-9]{64})"\},$', text, re.MULTILINE)
    previous = dict(sorted(entries))
    require(previous and lookup_header(previous) == text, "generated A2 lookup header is invalid")
    for name, digest in previous.items():
        parse_pin(name, digest)
    return previous


def stage(args):
    require(SHA256.fullmatch(args.manifest_sha256), "expected an independently supplied manifest SHA-256")
    manifest_dir, manifest_name = os.path.split(args.manifest)
    require(manifest_name not in ("", ".", ".."), "expected a manifest filename")
    output = Path(args.output)
    require(not Path(args.manifest).is_relative_to(output), "manifest must be outside the generated stage")
    with open_directory(manifest_dir) as inputs:
        with open_file(inputs, manifest_name) as (source, _):
            data = source.read()
        require(hashlib.sha256(data).hexdigest() == args.manifest_sha256, "manifest SHA-256 mismatch")
        pins = approval_pins(data, args.sdk_version, args.provider_build)

        # Check all approved bytes in private scratch before updating the build tree.
        # Only the generated stage directory may be enumerated.
        with open_directory(output.parent):
            output.mkdir(mode=0o755, exist_ok=True)
        with open_directory(output) as stage_dir, tempfile.TemporaryDirectory(prefix=".a2-", dir=output) as scratch:
            resources = output / RESOURCE_NAME
            previous_pins = existing_stage_pins(output)
            check_resources(resources, pins, check_hashes=False)
            if previous_pins == pins:
                check_resources(resources, pins, complete=True, check_hashes=True)
            header = output / HEADER_NAME
            if os.path.lexists(header):
                with open_directory(output) as directory, open_file(directory, HEADER_NAME):
                    pass

            for name, digest in pins.items():
                with open_file(inputs, name) as (source, info), (Path(scratch) / name).open("wb") as copy:
                    require(record_digest(source, info.st_size, name, copy) == digest,
                            f"record SHA-256 mismatch: {name}")

            generated = Path(scratch) / HEADER_NAME
            generated.write_text(lookup_header(pins), encoding="utf-8")
            resources.mkdir(mode=0o755, exist_ok=True)
            with open_directory(resources) as directory:
                os.fchmod(directory, 0o755)
            targets = [resources / name for name in pins]
            for target in [*targets, header]:
                copy = Path(scratch) / target.name
                copy.chmod(0o644)
                if not unchanged(copy, target):
                    copy.replace(target)
            os.fchmod(stage_dir, 0o755)
            check_resources(resources, pins, complete=True, check_hashes=True)

    # Only safe, canonical names and hex hashes reach CMake's list handling.
    for name, digest in pins.items():
        print(f"{name}:{digest}")


def unchanged(copy, target):
    try:
        with open_directory(target.parent) as parent, open_file(parent, target.name) as (current, info):
            if stat.S_IMODE(info.st_mode) != 0o644 or info.st_size != copy.stat().st_size:
                return False
            with copy.open("rb") as proposed:
                for block in iter(lambda: proposed.read(1024 * 1024), b""):
                    if block != current.read(len(block)):
                        return False
                return not current.read(1)
    except FileNotFoundError:
        return False


def audit(args):
    pins = {}
    for entry in args.pin:
        name, _, digest = entry.partition(":")
        parse_pin(name, digest)
        pins[name] = digest
    output = Path(args.output)
    require(existing_stage_pins(output) == pins, "generated A2 lookup does not match approved records")
    check_resources(output / RESOURCE_NAME, pins, complete=True)
    bundle_resources = Path(args.bundle_contents) / "Resources" / RESOURCE_NAME
    check_resources(bundle_resources, pins, complete=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    commands = parser.add_subparsers(dest="command", required=True)
    prepare = commands.add_parser("stage", allow_abbrev=False)
    prepare.add_argument("--manifest", required=True)
    prepare.add_argument("--manifest-sha256", required=True)
    prepare.add_argument("--sdk-version", required=True)
    prepare.add_argument("--provider-build", required=True)
    prepare.add_argument("--output", required=True)
    check = commands.add_parser("audit", allow_abbrev=False)
    check.add_argument("--output", required=True)
    check.add_argument("--bundle-contents", required=True)
    check.add_argument("pin", nargs="+")
    args = parser.parse_args()
    try:
        if args.command == "stage":
            stage(args)
        else:
            audit(args)
    except (OSError, ValueError, RecursionError) as error:
        parser.exit(1, f"A2 calibration: {error}\n")


if __name__ == "__main__":
    main()
