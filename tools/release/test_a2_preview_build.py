"""Check the preview identity in linked arm64 images and the CMake route split."""

import argparse
import json
from pathlib import Path
import struct
import subprocess


def section_bytes(image):
    data = Path(image).read_bytes()
    if len(data) < 32 or struct.unpack_from("<I", data)[0] != 0xFEEDFACF:
        raise ValueError("expected a thin arm64 Mach-O image")
    _, cpu, _, kind, count, commands_size, _, _ = struct.unpack_from("<8I", data)
    if cpu != 0x0100000C or kind not in (2, 6, 8) or not 0 < count <= 256:
        raise ValueError("invalid arm64 Mach-O header")
    end = 32 + commands_size
    if end > len(data):
        raise ValueError("truncated Mach-O commands")
    position = 32
    preview = []
    strict = []
    for _ in range(count):
        if position + 8 > end:
            raise ValueError("truncated Mach-O command")
        command, size = struct.unpack_from("<II", data, position)
        if size < 8 or size % 8 or position + size > end:
            raise ValueError("invalid Mach-O command")
        if command == 0x19:  # LC_SEGMENT_64
            if size < 72:
                raise ValueError("short Mach-O segment")
            segment = data[position + 8:position + 24].split(b"\0", 1)[0]
            vmaddr, vmsize, fileoff, filesize = struct.unpack_from("<QQQQ", data, position + 24)
            count_sections = struct.unpack_from("<I", data, position + 64)[0]
            if size != 72 + count_sections * 80 or fileoff + filesize > len(data):
                raise ValueError("invalid Mach-O segment size")
            for index in range(count_sections):
                section = position + 72 + index * 80
                name = data[section:section + 16].split(b"\0", 1)[0]
                owner = data[section + 16:section + 32].split(b"\0", 1)[0]
                if name not in (b"__t3k_a2_preview", b"__t3k_a2_timing"):
                    continue
                address, length, offset = struct.unpack_from("<QQI", data, section + 32)
                flags = struct.unpack_from("<I", data, section + 64)[0]
                if (segment != owner or not length or address < vmaddr or
                        address + length > vmaddr + vmsize or offset < max(end, fileoff) or
                        offset + length > fileoff + filesize or address - vmaddr != offset - fileoff or
                        flags & 0xFF):
                    raise ValueError("invalid mapped A2 identity section")
                (preview if name == b"__t3k_a2_preview" else strict).append(
                    (owner, data[offset:offset + length]))
        position += size
    if position != end or len(preview) != 1 or strict:
        raise ValueError("preview needs exactly one identity and no strict timing section")
    if preview[0][0] != b"__DATA_CONST":
        raise ValueError("preview identity is in the wrong segment")
    return preview[0][1]


def check_binary(args):
    expected = json.dumps({
        "manifest_sha256": args.manifest_sha256,
        "provider_build": args.provider_build,
        "schema": "t3k.a2-preview-records.v1",
        "sdk_version": "1.333.0",
    }, sort_keys=True, separators=(",", ":")).encode("utf-8") + b"\0"
    for image in args.images:
        if section_bytes(image) != expected:
            raise ValueError(f"preview identity bytes differ: {image}")
        print(f"preview identity PASS: {image}")


def check_mixed(args):
    command = ["cmake", "-S", str(args.source), "-B", str(args.build), "-G", "Ninja",
               "-DCMAKE_BUILD_TYPE=Release", f"-DCMAKE_PREFIX_PATH={args.sdk_prefix}",
               "-DT3K_PROCESSOR_ONLY=ON", "-DT3K_A2_PREVIEW_MANIFEST=/preview.json",
               "-DT3K_A2_PREVIEW_MANIFEST_SHA256=" + "1" * 64,
               "-DT3K_A2_PREVIEW_PROVIDER_BUILD=preview",
               "-DT3K_A2_CALIBRATION_MANIFEST=/strict.json"]
    result = subprocess.run(command, text=True, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, check=False)
    if result.returncode == 0 or "Preview and qualified A2 resources need separate builds" not in result.stdout:
        raise ValueError(f"mixed preview/strict configure did not refuse correctly:\n{result.stdout}")
    print("mixed preview/strict configure refused before staging")


def main():
    parser = argparse.ArgumentParser()
    sub = parser.add_subparsers(dest="mode", required=True)
    binary = sub.add_parser("binary")
    binary.add_argument("--manifest-sha256", required=True)
    binary.add_argument("--provider-build", required=True)
    binary.add_argument("images", nargs="+")
    binary.set_defaults(run=check_binary)
    mixed = sub.add_parser("mixed")
    mixed.add_argument("--source", type=Path, required=True)
    mixed.add_argument("--build", type=Path, required=True)
    mixed.add_argument("--sdk-prefix", type=Path, required=True)
    mixed.set_defaults(run=check_mixed)
    args = parser.parse_args()
    args.run(args)


if __name__ == "__main__":
    main()
