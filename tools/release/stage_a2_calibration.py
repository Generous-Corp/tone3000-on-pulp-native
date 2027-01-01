"""Stage opaque, operator-approved A2 calibration bytes for macOS bundles.

After an interrupted stage, discard the generated Tone3000A2Calibration
directory and affected generated bundles, then reconfigure with the same pins.
Keep the approved input directory intact.

The pinned manifest has sdk_version, provider_build, and records fields.
Each record is an object with filename and sha256 fields. Files are exact-name
siblings of the manifest. The approval and payload validation happen upstream.
"""
import argparse
from contextlib import ExitStack, contextmanager, suppress
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import sys
import secrets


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

    entries = []
    for record in records:
        require(isinstance(record, dict) and record.keys() == {"filename", "sha256"},
                "expected only filename and sha256 for each approved record")
        entries.append((record["filename"], record["sha256"]))
    return checked_pins(entries)


def checked_pins(entries):
    pins = {}
    names = set()
    tiers = {}
    for filename, digest in entries:
        model, os_build, tier = parse_pin(filename, digest)
        require(filename.lower() not in names, f"duplicate or case-colliding record: {filename}")
        names.add(filename.lower())
        pins[filename] = digest
        tiers.setdefault((model, os_build), set()).add(tier)
    require(pins, "expected a nonempty set of approved records")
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
            check_exact_name(fd, component)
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


@contextmanager
def subdirectory(parent, name):
    """Create or open a child of the directory we validated, never a link."""
    require(name not in ("", ".", "..") and "/" not in name, "invalid generated directory")
    try:
        os.mkdir(name, 0o755, dir_fd=parent)
    except FileExistsError:
        created = False
    else:
        created = True
    child = os.open(name, DIRECTORY_FLAGS, dir_fd=parent)
    try:
        check_exact_name(child, name)
        if created:
            os.fchmod(child, 0o755)
        yield child
    finally:
        os.close(child)


@contextmanager
def bundle_directory(stage_parent, relative):
    with ExitStack() as scope:
        current = stage_parent
        for part in (*relative.parts, "Resources"):
            current = scope.enter_context(subdirectory(current, part))
        yield current


@contextmanager
def replacement(parent, name):
    """Write and rename within a pinned directory, without modifying old inodes."""
    temporary = ".a2-" + secrets.token_hex(16)
    fd = os.open(temporary, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW,
                 0o600, dir_fd=parent)
    try:
        with os.fdopen(fd, "wb") as output:
            yield output
            output.flush()
            os.fchmod(output.fileno(), 0o644)
        os.replace(temporary, name, src_dir_fd=parent, dst_dir_fd=parent)
    except BaseException:
        with suppress(FileNotFoundError):
            os.unlink(temporary, dir_fd=parent)
        raise


def previous_generation(parent, name):
    try:
        with open_file(parent, name) as (source, info):
            require(info.st_size <= MAX_RECORD_BYTES, "generated A2 lookup is too large")
            text = source.read().decode("utf-8")
    except FileNotFoundError:
        return None
    except UnicodeDecodeError as error:
        raise ValueError("generated A2 lookup header is invalid") from error
    entries = re.findall(r'^    \{"([^"]+)", "([a-f0-9]{64})"\},$', text, re.MULTILINE)
    previous = checked_pins(entries)
    require(lookup_header(previous) == text, "generated A2 lookup header is invalid")
    return previous


def verify_sources(directory, pins):
    for name, digest in pins.items():
        with open_file(directory, name) as (source, info):
            require(record_digest(source, info.st_size, name) == digest,
                    f"record SHA-256 mismatch: {name}")


def install_generation(inputs, destination, metadata, receipt, pins, *, bundle=False):
    # A previous generation is authority only for retiring its own intact
    # files. Never repair unexpected or tampered files as part of an update.
    previous = previous_generation(metadata, receipt)
    if previous:
        retired = {name.lower() for name in previous.keys() - pins.keys()}
        require(not any(name.lower() in retired for name in pins),
                "case-only A2 record rename requires a clean build")
    try:
        os.stat(RESOURCE_NAME, dir_fd=destination, follow_symlinks=False)
    except FileNotFoundError:
        present = False
    else:
        present = True
    if not bundle and bool(previous) != present:
        raise ValueError("generated A2 stage is incomplete. Remove the generated stage and reconfigure")
    with subdirectory(destination, RESOURCE_NAME) as resources:
        if present:
            expected = previous or pins
            names = set(os.listdir(resources))
            require(names <= expected.keys(), f"unexpected entries in {RESOURCE_NAME}: {sorted(names - expected.keys())}")
            require(names == expected.keys(), "missing approved records in generated A2 directory")
            verify_sources(resources, expected)
            if previous == pins:
                return
        for name, digest in pins.items():
            if present and previous and previous.get(name) == digest:
                continue
            with open_file(inputs, name) as (source, info), replacement(resources, name) as copy:
                require(record_digest(source, info.st_size, name, copy) == digest,
                        f"record SHA-256 mismatch: {name}")
        if present and previous:
            for name in previous.keys() - pins.keys():
                os.unlink(name, dir_fd=resources)
        require(set(os.listdir(resources)) == pins.keys(), "unexpected entries after staging")
        verify_sources(resources, pins)
        with replacement(metadata, receipt) as generated:
            generated.write(lookup_header(pins).encode("utf-8"))


# A GPU release ships exactly one reviewed Lite/Full calibration pair: the
# target whose worker trials and live hosts were verified. Records from other
# machines stay evidence and never reach a stage, installer or publication,
# whatever their hashes. Ordered Lite, Full.
RELEASE_A2_PAIRS = {
    "0.0.5": ("Mac17,7-26C62-lite.json", "Mac17,7-26C62-full.json"),
}


def require_release_pair(release_version, names):
    """Require exactly the reviewed pair for this release. Order-insensitive."""
    expected = RELEASE_A2_PAIRS.get(release_version)
    require(expected is not None, f"release {release_version} has no reviewed A2 calibration pair")
    names = list(names)
    require(len(names) == len(expected) and all(isinstance(name, str) for name in names)
            and set(names) == set(expected),
            f"release {release_version} A2 calibration inventory must be exactly {', '.join(expected)}")


def require_reviewed_pair(names):
    """Direct commands carry no release. Accept only a pair some release reviewed."""
    names = list(names)
    for release in RELEASE_A2_PAIRS:
        try:
            require_release_pair(release, names)
            return
        except ValueError:
            pass
    require(False, "A2 calibration inventory is not a reviewed release pair")


def check_release_sdk(release_version, sdk_version):
    # The installer imports this module through the timing verifier.
    from validate_v004 import approved_sdk_for_version

    approved = approved_sdk_for_version(release_version)
    require(sdk_version == approved.sdk,
            f"A2 release approvals require Pulp_VERSION {approved.sdk} (got {sdk_version})")


def stage(args):
    check_release_sdk(args.release_version, args.sdk_version)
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
        require_release_pair(args.release_version, pins)
        verify_sources(inputs, pins)
        with open_directory(output.parent) as parent, subdirectory(parent, output.name) as stage_dir:
            install_generation(inputs, stage_dir, stage_dir, HEADER_NAME, pins)
    # Reopen through the public path for the independent consumer check.
    audit_stage(output, pins)
    for name, digest in pins.items():
        print(f"{name}:{digest}")


def audit_stage(output, pins):
    with open_directory(output) as directory:
        require(previous_generation(directory, HEADER_NAME) == pins,
                "generated A2 lookup does not match approved records")
    check_resources(output / RESOURCE_NAME, pins, complete=True)


def audit(args, *, populate=False):
    pins = checked_pins(entry.split(":", 1) if ":" in entry else (entry, "") for entry in args.pin)
    output = Path(args.output)
    contents = Path(args.bundle_contents)
    require_reviewed_pair(pins)
    audit_stage(output, pins)
    if populate:
        # Only this build's product directories can receive generated data.
        relative = contents.relative_to(output.parent)
        require(len(relative.parts) >= 2 and relative.name == "Contents" and ".." not in relative.parts
                and not contents.is_relative_to(output), "invalid A2 bundle output directory")
        receipt = hashlib.sha256(os.fsencode(relative)).hexdigest() + ".pins"
        with open_directory(output.parent) as root, open_directory(output) as stage_dir, \
                open_directory(output / RESOURCE_NAME) as source, \
                subdirectory(stage_dir, "BundlePins") as metadata, \
                bundle_directory(root, relative) as resources:
            install_generation(source, resources, metadata, receipt, pins, bundle=True)
    check_resources(contents / "Resources" / RESOURCE_NAME, pins, complete=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    commands = parser.add_subparsers(dest="command", required=True)
    prepare = commands.add_parser("stage", allow_abbrev=False)
    prepare.add_argument("--manifest", required=True)
    prepare.add_argument("--manifest-sha256", required=True)
    prepare.add_argument("--sdk-version", required=True)
    prepare.add_argument("--release-version", required=True, help="check the product SDK pin before generating resources")
    prepare.add_argument("--provider-build", required=True)
    prepare.add_argument("--output", required=True)
    for mode in ("populate", "audit"):
        check = commands.add_parser(mode, allow_abbrev=False)
        check.add_argument("--output", required=True)
        check.add_argument("--bundle-contents", required=True)
        check.add_argument("pin", nargs="+")
    args = parser.parse_args()
    try:
        if args.command == "stage":
            stage(args)
        else:
            audit(args, populate=args.command == "populate")
    except (OSError, ValueError, RecursionError) as error:
        parser.exit(1, f"A2 calibration: {error}\n")


if __name__ == "__main__":
    main()
