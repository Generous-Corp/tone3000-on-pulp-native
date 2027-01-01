"""Bind a separately approved timing manifest to the staged A2 calibration bytes."""

import argparse
from fnmatch import fnmatchcase
import hashlib
import mmap
import os
from pathlib import Path
import struct

from a2_measured_timing import (
    LINK_HEADER, LINK_MAGIC, LINK_MAGIC_SIZE, measured_header, timing_link_blob, timing_link_checksum,
)
from stage_a2_calibration import (
    HEADER_NAME, MAX_RECORD_BYTES, RESOURCE_NAME, SHA256, approval_pins,
    audit_stage, lookup_header, open_directory, open_file,
    replacement, require, require_reviewed_pair,
)

TIMING_HEADER = "A2MeasuredTimingApprovals.hpp"
MAX_MANIFEST = 4 * 1024 * 1024
ADMISSION_EXECUTABLE_NAME = "TONE3000 Native Preview"


IDENTITY_PREFIX = b"T3K-A2-TIMING-v1="
LINK_PREFIX = b"T3K-A2-TIMING-LINK-v"
LINK_SECTION = "__DATA_CONST,__t3k_a2_timing"


def _cpp_bytes(data):
    values = ", ".join(f"0x{value:02x}" for value in data)
    return "{" + values + "}"


def timing_identity(calibration_sha256, timing_sha256, table):
    """Bind both externally approved byte streams and their generated table."""
    require(SHA256.fullmatch(calibration_sha256) and SHA256.fullmatch(timing_sha256),
            "expected independent approval hashes")
    return IDENTITY_PREFIX + (calibration_sha256 + ":" + timing_sha256 + ":" +
                              hashlib.sha256(table).hexdigest()).encode("ascii")


def timing_link_source(blob):
    checksum = timing_link_checksum(blob)
    return (b"\nnamespace t3k::a2 {\n"
            b"#if defined(__APPLE__)\n"
            b"__attribute__((used, section(\"" + LINK_SECTION.encode("ascii") + b"\")))\n"
            b"#endif\n"
            b"inline constexpr unsigned char a2TimingLinkedTable[] = " +
            _cpp_bytes(blob).encode("ascii") + b";\n"
            b"static_assert(a2TimingTableChecksum(a2MeasuredTimingApprovals) == " +
            f"0x{checksum:016x}ULL".encode("ascii") +
            b", \"generated timing rows disagree with linked rows\");\n"
            b"} // namespace t3k::a2\n")


def linked_section_bounds(data, section_name, error, *, expected_kind=None):
    """Return the half-open file range of a unique arm64 Mach-O DATA_CONST section."""
    require(len(data) >= 32 and data[:4] == b"\xcf\xfa\xed\xfe",
            "expected a thin arm64 Mach-O timing approval image")
    magic, cpu, subtype, kind, count, command_size, _, _ = struct.unpack_from("<8I", data)
    require((magic, cpu, subtype) == (0xfeedfacf, 0x0100000c, 0), error)
    require(kind in (2, 6, 8) and 0 < count <= 256 and command_size <= len(data) - 32,
            error)
    if expected_kind is not None:
        require(kind == expected_kind, "admission renderer must be MH_EXECUTE")
    command_end = 32 + command_size
    position = 32
    sections = []
    signature_offset = None
    for _ in range(count):
        require(position + 8 <= command_end, error)
        command, size = struct.unpack_from("<II", data, position)
        require(size >= 8 and size % 8 == 0 and position + size <= command_end, error)
        if command == 0x19:  # LC_SEGMENT_64
            require(size >= 72, error)
            segment = data[position + 8:position + 24].split(b"\0", 1)[0]
            vmaddr, vmsize, fileoff, filesize = struct.unpack_from("<QQQQ", data, position + 24)
            nsects = struct.unpack_from("<I", data, position + 64)[0]
            require(size == 72 + nsects * 80 and fileoff + filesize <= len(data), error)
            for index in range(nsects):
                section = position + 72 + index * 80
                name = data[section:section + 16].split(b"\0", 1)[0]
                section_segment = data[section + 16:section + 32].split(b"\0", 1)[0]
                if name != section_name:
                    continue
                address, length, offset = struct.unpack_from("<QQI", data, section + 32)
                flags = struct.unpack_from("<I", data, section + 64)[0]
                require(segment == section_segment == b"__DATA_CONST" and flags & 0xff == 0, error)
                require(length > 0 and address >= vmaddr and address + length <= vmaddr + vmsize
                        and offset >= max(command_end, fileoff) and offset + length <= fileoff + filesize
                        and address - vmaddr == offset - fileoff, error)
                sections.append((offset, offset + length))
        elif command == 0x1d:  # LC_CODE_SIGNATURE
            require(size == 16 and signature_offset is None, error)
            signature_offset, signature_size = struct.unpack_from("<II", data, position + 8)
            require(signature_offset >= command_end and signature_size > 0 and
                    signature_offset + signature_size <= len(data), error)
        position += size
    require(position == command_end and len(sections) <= 1, error)
    if sections:
        start, end = sections[0]
        require(signature_offset is None or end <= signature_offset, error)
        return start, end
    return None


def executable_identity(source, expected, *, linked=None, admission=False):
    """Check that exactly one approved table is mapped in the linked product."""
    with mmap.mmap(source.fileno(), 0, access=mmap.ACCESS_READ) as data:
        if expected is None:
            # Retirement also visits unrelated nested helpers. A universal
            # helper is fine only when no slice has timing evidence.
            require(all(data.find(tag) < 0 for tag in (IDENTITY_PREFIX, LINK_PREFIX, b"__t3k_a2_timing")),
                    "linked product retains a withdrawn timing approval")
            return
        bounds = linked_section_bounds(data, b"__t3k_a2_timing", "invalid linked A2 timing section",
                                       expected_kind=2 if admission else None)
        mismatch = "linked product has mismatched timing approval or mismatched timing rows"
        require(bounds is not None and linked is not None, mismatch)
        start, end = bounds
        # The identity follows the fixed header and two binary SHA-256 fields.
        # Other digest bytes may happen to contain either marker. Their exact
        # values are already covered by comparison with the regenerated table.
        require(end - start == len(linked) and data[start:end] == linked and
                linked.startswith(LINK_MAGIC.ljust(LINK_MAGIC_SIZE, b"\0")) and
                expected.startswith(IDENTITY_PREFIX) and
                linked.startswith(expected + b"\0", LINK_HEADER.size + 64), mismatch)
        for marker in (IDENTITY_PREFIX, LINK_PREFIX):
            # Reject any occurrence not wholly inside the approved range,
            # including a prefix straddling either boundary.
            overlap = len(marker) - 1
            require(data.find(marker, 0, start + overlap) < 0 and
                    data.find(marker, end - overlap) < 0,
                    "linked product has an ambiguous timing approval")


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


def staged_table(args):
    for name in ("calibration", "calibration_sha256", "timing", "timing_sha256",
                 "sdk_version", "provider_build", "output"):
        require(getattr(args, name, None) not in (None, ""), f"missing timing argument: {name}")
    output = Path(args.output)
    approved = manifest(args.calibration, args.calibration_sha256, output)
    timing = manifest(args.timing, args.timing_sha256, output)
    pins = approval_pins(approved, args.sdk_version, args.provider_build)
    require_reviewed_pair(pins)
    audit_stage(output, pins)
    with open_directory(output / RESOURCE_NAME) as resources:
        records = {name: read_checked(resources, name, MAX_RECORD_BYTES, pin)
                   for name, pin in pins.items()}
    generated = measured_header(timing, pins, records, args.sdk_version, args.provider_build)
    identity = timing_identity(args.calibration_sha256, args.timing_sha256, generated)
    linked = timing_link_blob(timing, records, args.sdk_version, args.provider_build,
                              args.calibration_sha256, args.timing_sha256, identity)
    # The link record is a pointer-free serialization of the numeric rows. It
    # is placed beside the generated table so the production anchor compiles
    # the actual approved values into a dedicated Darwin data section.
    generated += timing_link_source(linked)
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

    return identity, linked


def stage_timing(args):
    return staged_table(args)[0]


def check_bundle(contents, expected, *, linked=None, retired=False, admission=False):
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
            name = names.pop()
            if admission:
                require(name == ADMISSION_EXECUTABLE_NAME,
                        "admission renderer has unexpected executable filename")
            with open_file(directory, name) as (source, info):
                require(info.st_size > 0, "bundle executable is empty")
                executable_identity(source, None if retired and not calibrated else expected,
                                    linked=linked, admission=admission)
    except FileNotFoundError:
        if not retired or (calibrated and expected is not None):
            raise


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("mode", choices=("generate", "audit", "audit-bundle", "audit-retired", "withdraw"))
    parser.add_argument("--admission-image", action="store_true")
    for arg in ("calibration", "calibration-sha256", "timing", "timing-sha256",
                "sdk-version", "provider-build", "output", "bundle-contents"):
        parser.add_argument("--" + arg)
    try:
        args = parser.parse_args()
        identity, linked = (None, None) if args.mode == "withdraw" else staged_table(args)
        if args.mode in ("audit-bundle", "audit-retired", "withdraw"):
            require(args.bundle_contents, "missing timing argument: bundle-contents")
            check_bundle(args.bundle_contents, identity, linked=linked,
                         retired=args.mode != "audit-bundle", admission=args.admission_image)
    except (OSError, ValueError, RecursionError) as exc:
        parser.exit(1, f"A2 timing: {exc}\n")


if __name__ == "__main__":
    main()
