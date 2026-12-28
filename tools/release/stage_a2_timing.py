"""Bind a separately approved timing manifest to the staged A2 calibration bytes."""

import argparse
from fnmatch import fnmatchcase
import hashlib
import mmap
import os
from pathlib import Path

from a2_measured_timing import measured_header
from stage_a2_calibration import (
    HEADER_NAME, MAX_RECORD_BYTES, RESOURCE_NAME, SHA256, approval_pins,
    audit_stage, lookup_header, open_directory, open_file,
    replacement, require,
)

TIMING_HEADER = "A2MeasuredTimingApprovals.hpp"
MAX_MANIFEST = 4 * 1024 * 1024


IDENTITY_PREFIX = b"T3K-A2-TIMING-v1="


def timing_identity(calibration_sha256, timing_sha256, table):
    """Bind both externally approved byte streams and their generated table."""
    require(SHA256.fullmatch(calibration_sha256) and SHA256.fullmatch(timing_sha256),
            "expected independent approval hashes")
    return IDENTITY_PREFIX + (calibration_sha256 + ":" + timing_sha256 + ":" +
                              hashlib.sha256(table).hexdigest()).encode("ascii")


def executable_identity(source, expected):
    """Check the linked product itself, including after a signing pass."""
    with mmap.mmap(source.fileno(), 0, access=mmap.ACCESS_READ) as data:
        pos = data.find(IDENTITY_PREFIX)
        if expected is None:
            require(pos < 0, "linked product retains a withdrawn timing approval")
            return
        require(pos >= 0, "linked product is missing its timing approval")
        while pos >= 0:
            require(data[pos:pos + len(expected) + 1] == expected + b"\0",
                    "linked product has a mismatched timing approval")
            pos = data.find(IDENTITY_PREFIX, pos + len(IDENTITY_PREFIX))


def read_checked(parent, name, limit, digest=None):
    with open_file(parent, name) as (source, info):
        require(0 < info.st_size <= limit, f"invalid size for {name}")
        data = source.read(info.st_size + 1)
        require(len(data) == info.st_size, f"size changed reading {name}")
        if digest is not None:
            require(hashlib.sha256(data).hexdigest() == digest, f"SHA-256 mismatch for {name}")
        return data


def manifest(path, digest, output):
    require(SHA256.fullmatch(digest), "expected independent lowercase SHA-256")
    parent, name = os.path.split(path)
    require(name not in ("", ".", "..") and not Path(path).is_relative_to(output),
            "approval inputs must be named files outside the generated stage")
    with open_directory(parent) as directory:
        return read_checked(directory, name, MAX_MANIFEST, digest)


def stage_timing(args):
    for name in ("calibration", "calibration_sha256", "timing", "timing_sha256",
                 "sdk_version", "provider_build", "output"):
        require(getattr(args, name, None) not in (None, ""), f"missing timing argument: {name}")
    output = Path(args.output)
    approved = manifest(args.calibration, args.calibration_sha256, output)
    timing = manifest(args.timing, args.timing_sha256, output)
    pins = approval_pins(approved, args.sdk_version, args.provider_build)
    audit_stage(output, pins)
    with open_directory(output / RESOURCE_NAME) as resources:
        records = {name: read_checked(resources, name, MAX_RECORD_BYTES, pin)
                   for name, pin in pins.items()}
    generated = measured_header(timing, pins, records, args.sdk_version, args.provider_build)
    identity = timing_identity(args.calibration_sha256, args.timing_sha256, generated)
    # Attach the identity to the table the consumer actually includes. Clang
    # retains this declaration through dead stripping. A pre-link receipt
    # cannot attest that a changed table reached the old product on disk.
    generated += (b'\nnamespace t3k::a2 {\n'
                  b'[[gnu::used]] inline constexpr char measuredTimingIdentity[] = "' +
                  identity + b'";\n}\n')
    require(0 < len(generated) <= MAX_MANIFEST, "invalid generated timing table size")
    with open_directory(output) as directory:
        require(read_checked(directory, HEADER_NAME, MAX_RECORD_BYTES) == lookup_header(pins).encode(),
                "A2 calibration lookup changed during preparation")
        if args.mode == "generate":
            try:
                existing = read_checked(directory, TIMING_HEADER, MAX_MANIFEST)
            except FileNotFoundError:
                existing = None
            if existing != generated:
                with replacement(directory, TIMING_HEADER) as stream:
                    stream.write(generated)
        require(read_checked(directory, TIMING_HEADER, MAX_MANIFEST) == generated,
                "generated A2 timing header differs from approved measurements")
    audit_stage(output, pins)

    return identity


def check_bundle(contents, expected, *, retired=False):
    contents = Path(contents)
    require(contents.name == "Contents", "expected bundle Contents directory")
    calibrated = os.path.lexists(contents / "Resources" / RESOURCE_NAME)
    # CMake also sees nested helper applications and empty output directories
    # before a first link. Only a retired calibrated product requires an
    # existing executable. Reject any surviving identity after withdrawal.
    try:
        with open_directory(contents / "MacOS") as directory:
            names = set(os.listdir(directory))
            # Shipping bundles carry the Vellum provider beside their main
            # image. The release verifier pins that library separately.
            providers = {name for name in names
                         if fnmatchcase(name, "libvellum-skia-dawn-provider-*.dylib")}
            require(len(providers) <= 1, "ambiguous Vellum provider inventory")
            for name in providers:
                with open_file(directory, name):
                    pass
            names -= providers
            if retired and not names and not calibrated:
                return
            require(len(names) == 1, "expected exactly one bundle executable")
            with open_file(directory, names.pop()) as (source, info):
                require(info.st_size > 0, "bundle executable is empty")
                executable_identity(source, None if retired and not calibrated else expected)
    except FileNotFoundError:
        if not retired or (calibrated and expected is not None):
            raise


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("mode", choices=("generate", "audit", "audit-bundle", "audit-retired", "withdraw"))
    for arg in ("calibration", "calibration-sha256", "timing", "timing-sha256",
                "sdk-version", "provider-build", "output", "bundle-contents"):
        parser.add_argument("--" + arg)
    try:
        args = parser.parse_args()
        identity = None if args.mode == "withdraw" else stage_timing(args)
        if args.mode in ("audit-bundle", "audit-retired", "withdraw"):
            require(args.bundle_contents, "missing timing argument: bundle-contents")
            check_bundle(args.bundle_contents, identity, retired=args.mode != "audit-bundle")
    except (OSError, ValueError, RecursionError) as exc:
        parser.exit(1, f"A2 timing: {exc}\n")


if __name__ == "__main__":
    main()
