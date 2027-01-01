"""Stage fresh, unsigned TONE3000 bundles with verified Pulp and Vellum archive identities."""

import argparse
from contextlib import ExitStack
import ctypes
import hashlib
import io
import json
import os
import plistlib
import re
import shutil
import stat
import struct
import subprocess
import sys
import tarfile
import tempfile
import zlib
from pathlib import Path

if __name__ == "__main__":
    sys.dont_write_bytecode = True

import a2_release_timing as timing_gate
import validate_v004 as gate
import preview_records
from validate_v004 import require
from verify_sdk_v004 import SOURCE, add_sdk_arguments, read_record, verify as verify_sdk
from stage_a2_calibration import (BUILD_ID as A2_BUILD_ID,
                                  RESOURCE_NAME as A2_RESOURCE_NAME,
                                  SHA256 as A2_SHA256,
                                  approval_pins as a2_approval_pins,
                                  check_resources as a2_check_resources,
                                  open_directory as a2_open_directory,
                                  open_file as a2_open_file,
                                  require_release_pair as a2_require_release_pair)


def release_version(args):
    return gate.expected_release_version(args)

# All five rehearsal formats contained this test client. A match blocks release.
CATALOG_FIXTURE_SHA256 = "8c39d93572ea4a8dbcbf4cf2c433b5435a5e384fe15dbebc48543062396cd405"

# 32/64-bit thin and universal Mach-O headers, in both byte orders.
MACH_HEADERS = {magic.to_bytes(4, order)
                for magic in (0xfeedface, 0xfeedfacf, 0xcafebabe, 0xcafebabf)
                for order in ("big", "little")}

ICNS_PNG_TYPES = {
    b"ic07", b"ic08", b"ic09", b"ic10", b"ic11", b"ic12", b"ic13", b"ic14",
    b"icp4", b"icp5", b"icp6",
}
ICNS_PNG_SIZES = {
    b"icp4": 16, b"icp5": 32, b"icp6": 64,
    b"ic11": 32, b"ic12": 64, b"ic07": 128,
    b"ic08": 256, b"ic13": 256, b"ic09": 512, b"ic14": 512, b"ic10": 1024,
}
ICNS_LEGACY_TYPES = {b"ic04", b"ic05"}
ICNS_INFO_TYPES = {b"info"}


DISTRIBUTION_RESOURCES = {
    "LICENSE": "native/LICENSE",
    "upstream-source.json": "upstream-source.json",
    "ModelNotices/NeuralAmpModelerCore.txt": "plugin/NeuralAmpModelerCore/LICENSE",
    "ModelNotices/NAM-A2-License.txt": "plugin/nam-a2-engine/LICENSE",
    "ModelNotices/NAM-A2-Notice.txt": "plugin/nam-a2-engine/NOTICE",
    "ModelNotices/QRCodeGenerator.txt": "native/vendor/qrcodegen/LICENSE.txt",
    **{f"ModelNotices/{name}.txt": f"native/licenses/{name}.txt"
       for name in ("nlohmann-json", "audio-dsp-tools-resampling", "lucide", "RobotoMono")},
    **{f"ModelNotices/Eigen-COPYING.{name}.txt": f"plugin/NeuralAmpModelerCore/Dependencies/eigen/COPYING.{name}"
       for name in ("APACHE", "BSD", "MINPACK", "MPL2", "README")},
}


def verify_build_configuration(args):
    version = release_version(args)
    expected = {
        "CMAKE_HOME_DIRECTORY": str(SOURCE / "native"),
        "CMAKE_BUILD_TYPE": "Release",
        "CMAKE_OSX_ARCHITECTURES": "arm64",
        "Pulp_DIR": str(args.sdk_prefix / "lib/cmake/Pulp"),
        "T3K_BUILD_VERSION": version,
        "T3K_REQUIRE_CATALOG_SIGN_IN": "ON",
        "T3K_AAX_PREVIEW": "ON",
        "T3K_MACOS_AUV3": "OFF",
        "T3K_PROCESSOR_ONLY": "OFF",
        "T3K_FORMAT_TEST_ONLY": "OFF",
        "PULP_ENABLE_AAX": "ON",
    }
    if version == "0.0.5":
        expected["T3K_REQUIRE_A2_PROVIDER"] = "ON"
    lines = (args.build / "CMakeCache.txt").read_text().splitlines()
    if gate.preview_requested(args):
        preview_records.check_cache(args, lines=lines)
    clients = [line for line in lines if line.startswith("T3K_CATALOG_CLIENT_ID:")]
    require(len(clients) == 1 and re.fullmatch(r"T3K_CATALOG_CLIENT_ID:STRING=[A-Za-z0-9._~-]+", clients[0]),
            "missing, duplicate or invalid CMake setting: T3K_CATALOG_CLIENT_ID")
    client = clients[0].partition("=")[2].encode("ascii")
    require(hashlib.sha256(client).hexdigest() != CATALOG_FIXTURE_SHA256,
            "T3K_CATALOG_CLIENT_ID is the catalog rehearsal fixture")
    for name, value in expected.items():
        actual = [line for line in lines if line.startswith(name + ":")]
        require(len(actual) == 1 and actual[0].partition("=")[2] == value,
                f"missing, duplicate or mismatched CMake setting: {name}")
        # Installed PulpConfig.cmake uses if(PULP_ENABLE_AAX) without an
        # option() declaration. -DPULP_ENABLE_AAX=ON remains UNINITIALIZED.
        if name == "PULP_ENABLE_AAX":
            require(actual[0] in ("PULP_ENABLE_AAX:BOOL=ON", "PULP_ENABLE_AAX:UNINITIALIZED=ON"),
                    "invalid CMake setting: PULP_ENABLE_AAX")
        if name.startswith("T3K_") and value in ("ON", "OFF"):
            require(actual[0] == f"{name}:BOOL={value}", f"unused or untyped CMake setting: {name}")
    if version == "0.0.5":
        a2_probe = [line for line in lines if line.startswith("_t3k_a2_api:")]
        require(a2_probe == ["_t3k_a2_api:INTERNAL=1"],
                "missing, stale, duplicate or untyped CMake setting: _t3k_a2_api")
    return client


def check_catalog_client(image, fmt, client):
    """Check the actual C strings in the governed executable, independent of cache edits."""
    error = f"{fmt}: invalid catalog client string section"
    sections = []

    def visit(offset, command, size):
        if command != 0x19:  # LC_SEGMENT_64
            return
        require(size >= 72, error)
        count, = struct.unpack_from("<I", image, offset + 64)
        require(size == 72 + count * 80, error)
        text = b"__TEXT".ljust(16, b"\0")
        if image[offset + 8:offset + 24] != text:
            return
        start, length = struct.unpack_from("<QQ", image, offset + 40)
        require(start + length <= len(image), error)
        for pos in range(offset + 72, offset + size, 80):
            name, segment = struct.unpack_from("<16s16s", image, pos)
            if name != b"__cstring".ljust(16, b"\0"):
                continue
            size_bytes, file_offset = struct.unpack_from("<QI", image, pos + 40)
            flags, = struct.unpack_from("<I", image, pos + 64)
            end = file_offset + size_bytes
            require(segment == text and flags & 0xff == 2  # S_CSTRING_LITERALS
                    and start <= file_offset < end <= start + length, error)
            sections.append((file_offset, end))

    commands_end = gate.walk_arm64_commands(io.BytesIO(image), 2 if fmt == "Standalone" else 8, error, visit)
    require(len(sections) == 1, error)
    start, end = sections[0]
    require(start >= commands_end and image[end - 1] == 0, error)
    literals = image[start:end].split(b"\0")
    require(not any(hashlib.sha256(value).hexdigest() == CATALOG_FIXTURE_SHA256 for value in literals if value),
            f"{fmt}: executable contains the catalog rehearsal fixture")
    require(literals.count(client) == 1, f"{fmt}: missing or duplicate configured catalog client")


def governed_checksums(args, builds):
    """Use a checksums file saved by the governed build, before staging or signing."""
    record = args.build_checksums.read_bytes()
    require(hashlib.sha256(record).hexdigest() == args.build_checksums_sha256,
            "governed build receipt digest mismatch")
    remaining = {str((bundle / "Contents/MacOS" / gate.NAME).relative_to(args.build)): gate.BUNDLES[relative]
                 for relative, bundle in builds.items()}
    digests = {}
    for line in record.decode("utf-8").splitlines():
        digest, _, path = line.partition("  ")
        require(gate.HEX64.fullmatch(digest) and path in remaining,
                "invalid, duplicate or unexpected file in governed build receipt")
        digests[remaining.pop(path)] = digest
    require(not remaining, "missing executable in governed build receipt")
    return digests


def check_unsigned(bundle):
    # The Apple linker can supply an ad-hoc signature even before release signing.
    result = subprocess.run(["codesign", "--display", "--verbose=4", bundle],
                            capture_output=True, text=True)
    require((result.returncode == 0 and "Signature=adhoc" in result.stderr.splitlines())
            or (result.returncode == 1 and "code object is not signed at all" in result.stderr),
            f"expected an unsigned or linker-signed build before PACE and Developer ID signing: {bundle}")


def preflight_bom(root, version=gate.VERSION):
    """Exercise native packaging before spending a signing or notarization attempt."""
    package = root.parent / "preflight.pkg"
    component = root.parent / "expanded"
    gate.run("pkgbuild", "--root", root, "--identifier", gate.BUNDLE_ID + ".preflight",
             "--version", version, "--install-location", "/", package)
    gate.run("pkgutil", "--expand", package, component)
    paths = gate.check_bom(component, root, gate.run,
                           appledouble_hint=". On macOS, rerun staging from scratch with /usr/bin/python3.")
    gate.check_bom_types(component, root, paths, gate.run)
    print(f"PASS: unsigned preflight BOM matched {len(paths)} staged paths, zero AppleDouble members")


def _third_party_notices_text(notices):
    result = (f"Third-party notices for {notices['product']} ({notices['format']})\n\n"
              "This software includes the third-party components listed below.\n")
    missing = notices.get("sdks_without_manifest", [])
    if missing:
        result += "No notices manifest was available for: " + ", ".join(missing) + ".\n"
    result += "\n"
    for notice in notices["notices"]:
        result += "=" * 64 + "\n"
        result += f"{notice['name']} {notice['version']} ({notice['license']})\n"
        if notice.get("source"):
            result += notice["source"] + "\n"
        result += "\n" + notice["license_text"] + "\n"
    return result


def _shipping_marker(value):
    return value.upper().replace("-", "_").replace(".", "_")


def _valid_argb(payload, size):
    if not payload.startswith(b"ARGB"):
        return False
    expected = size * size
    offset = 4
    for _ in range(4):
        decoded = 0
        while decoded < expected and offset < len(payload):
            control = payload[offset]
            offset += 1
            if control >= 128:
                run = control - 125
                if offset >= len(payload):
                    return False
                offset += 1
            else:
                run = control + 1
                offset += run
            if run <= 0 or decoded + run > expected:
                return False
            decoded += run
        if decoded != expected:
            return False
    return offset == len(payload)


def _valid_png(data, expected_size=None):
    signature = b"\x89PNG\r\n\x1a\n"
    if not data.startswith(signature):
        return False
    offset = len(signature)
    header = None
    idat = []
    seen_plte = False
    closed_idat = False
    seen_end = False
    while offset + 12 <= len(data):
        length = int.from_bytes(data[offset:offset + 4], "big")
        kind = data[offset + 4:offset + 8]
        end = offset + 12 + length
        if end > len(data):
            return False
        payload = data[offset + 8:offset + 8 + length]
        expected_crc = int.from_bytes(data[offset + 8 + length:end], "big")
        if zlib.crc32(kind + payload) & 0xffffffff != expected_crc:
            return False
        # PNG chunk type codes are four ASCII letters. A critical chunk has an
        # uppercase first letter and the only critical chunks accepted here are
        # the four required by the PNG format. Rejecting other critical chunks
        # keeps an ICNS member from smuggling unvalidated image semantics.
        if (len(kind) != 4
                or not all(65 <= char <= 90 or 97 <= char <= 122 for char in kind)
                or (65 <= kind[0] <= 90 and kind not in {b"IHDR", b"PLTE", b"IDAT", b"IEND"})):
            return False
        if header is None and kind != b"IHDR":
            return False
        if kind == b"IHDR":
            if header is not None or length != 13:
                return False
            header = payload
        elif kind == b"PLTE":
            if seen_plte or idat or length < 3 or length > 768 or length % 3:
                return False
            seen_plte = True
        elif kind == b"IDAT":
            if length == 0 or closed_idat:
                return False
            idat.append(payload)
        elif kind == b"IEND":
            seen_end = length == 0 and end == len(data)
            if not seen_end:
                return False
        elif idat:
            # IDAT chunks must be consecutive. Ancillary chunks are allowed
            # before or after the run, but a later IDAT would be ambiguous.
            closed_idat = True
        offset = end
        if seen_end:
            break
    if header is None or not idat or not seen_end:
        return False
    width, height, bit_depth, color_type, compression, filter_method, interlace = struct.unpack(
        ">IIBBBBB", header)
    channels = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}.get(color_type)
    allowed_depths = {0: (1, 2, 4, 8, 16), 2: (8, 16),
                      3: (1, 2, 4, 8), 4: (8, 16), 6: (8, 16)}
    if (width == 0 or height == 0 or (expected_size is not None
                                     and (width != expected_size or height != expected_size))
            or channels is None or bit_depth not in allowed_depths.get(color_type, ())
            or (color_type == 3 and not seen_plte)
            or (color_type in (0, 4) and seen_plte)
            or compression != 0 or filter_method != 0 or interlace != 0):
        return False
    bytes_per_sample = bit_depth // 8
    row_bytes = width * channels * bytes_per_sample
    if row_bytes > 64 * 1024 * 1024 or height > 64 * 1024 * 1024 // max(1, row_bytes):
        return False
    expected_length = (row_bytes + 1) * height
    try:
        decompressor = zlib.decompressobj()
        decoded = decompressor.decompress(b"".join(idat), expected_length + 1)
        if decompressor.unconsumed_tail:
            return False
        decoded += decompressor.flush()
    except zlib.error:
        return False
    if (len(decoded) != expected_length or decompressor.unused_data or not decompressor.eof):
        return False
    bytes_per_pixel = max(1, channels * bytes_per_sample)
    previous = bytearray(row_bytes)
    cursor = 0
    has_pixel_data = False
    for _ in range(height):
        filter_type = decoded[cursor]
        cursor += 1
        encoded = decoded[cursor:cursor + row_bytes]
        cursor += row_bytes
        if filter_type not in (0, 1, 2, 3, 4):
            return False
        row = bytearray(row_bytes)
        for index, value in enumerate(encoded):
            left = row[index - bytes_per_pixel] if index >= bytes_per_pixel else 0
            up = previous[index]
            up_left = previous[index - bytes_per_pixel] if index >= bytes_per_pixel else 0
            if filter_type == 0:
                predictor = 0
            elif filter_type == 1:
                predictor = left
            elif filter_type == 2:
                predictor = up
            elif filter_type == 3:
                predictor = (left + up) // 2
            else:
                p = left + up - up_left
                pa, pb, pc = abs(p - left), abs(p - up), abs(p - up_left)
                predictor = left if pa <= pb and pa <= pc else up if pb <= pc else up_left
            row[index] = (value + predictor) & 0xff
        has_pixel_data = has_pixel_data or any(row)
        previous = row
    return has_pixel_data


def check_shipping_report(resources, fmt, executable, report_executable, checker):
    """Re-run Pulp's shipping inspection against the exact staged executable.

    The report's path and size fields are not an executable identity. A stale
    report can otherwise pass when a same-sized binary replaces the original at
    the same path. The SDK checker recomputes all report fields from the staged
    bytes. Only its artifact path varies between the staged copy and the
    governed build report, so that one field is normalized before comparison.
    """
    require(checker.is_file() and not checker.is_symlink(),
            f"{fmt}: missing shipping artifact checker")
    control_fmt = "AUv2" if fmt == "AU" else fmt
    stem = f"Tone3000Native.{control_fmt}.control-shipping"
    report = resources / (stem + "-report.json")
    inspector = resources / "Tone3000Native.inspector-capabilities.json"
    shipping = resources / (stem + ".json")
    with tempfile.TemporaryDirectory(prefix=".tone3000-shipping-report-") as temporary:
        output = Path(temporary) / "inspection.json"
        subprocess.run(
            ["cmake", f"-DARTIFACT={executable}", f"-DMANIFEST={inspector}",
             f"-DSHIPPING_MANIFEST={shipping}", "-DCXX_COMPILER=/usr/bin/c++",
             f"-DREPORT={output}", "-P", str(checker)],
            cwd=temporary, check=True, capture_output=True, text=True, timeout=100)
        require(output.is_file() and not output.is_symlink(),
                f"{fmt}: shipping checker did not produce a report")
        generated = read_record(output)
    expected = read_record(report)
    require(isinstance(generated.get("artifact"), str)
            and isinstance(expected.get("artifact"), str),
            f"{fmt}: shipping checker report has no artifact identity")
    generated["artifact"] = expected["artifact"]
    require(generated == expected,
            f"{fmt}: shipping report differs from inspection of governed executable")


def check_generated_resources(resources, fmt, executable=None, expected_generated=None,
                             report_executable=None, shipping_checker=None, a2_pins=None):
    # PulpControlShipping, PulpThirdPartyNotices and pulp_app_icon contribute
    # these files in addition to the checked-in notices and build information.
    control_fmt = "AUv2" if fmt == "AU" else fmt
    stem = f"Tone3000Native.{control_fmt}.control-shipping"
    controls = dict(format=control_fmt, platform="darwin", architectures=["arm64"],
                    profile="production-stripped")
    records = {
        "ThirdPartyNotices.json": dict(schema="pulp.third-party-notices.v1", product=gate.NAME,
                                       target="Tone3000Native_" + fmt, format=fmt),
        "Tone3000Native.inspector-capabilities.json": dict(
            schema="dev.pulp.control/artifact-manifest@1", schema_version=1, target="Tone3000Native",
            product_name=gate.NAME, bundle_id=gate.BUNDLE_ID, profile="production-stripped",
            endpoint_included=False, capabilities=[]),
        stem + ".json": dict(schema="dev.pulp.control/shipping-artifact@1", schema_version=1,
                            target="Tone3000Native", artifact_target="Tone3000Native_" + fmt,
                            ordinary_production=True, capability_count=0, **controls),
        stem + "-report.json": dict(schema="dev.pulp.control/shipping-report@1", verdict="pass", **controls),
    }
    inspector = resources / "Tone3000Native.inspector-capabilities.json"
    shipping = resources / (stem + ".json")
    report = resources / (stem + "-report.json")
    required = [inspector, shipping, report]
    required.extend((resources / "ThirdPartyNotices.json",
                     resources / "ThirdPartyNotices.txt"))
    if fmt != "AAX":
        required.append(resources / "AppIcon.icns")
    require(all(path.is_file() and not path.is_symlink() for path in required),
            f"{fmt}: missing or incomplete control manifest set")
    if executable is not None:
        artifact_executable = report_executable or executable
        require(executable.is_file() and not executable.is_symlink(),
                f"{fmt}: governed executable is missing")
        records[report.name].update(
            artifact=str(artifact_executable.resolve()), artifact_size_bytes=executable.stat().st_size,
            symbol_scanner="nm", dependency_scanner="otool", architecture_scanner="lipo",
            packaged_dependency_binaries_scanned=1)
    base = {"LICENSE", "upstream-source.json", "ModelNotices", "pulp-build-info.json"}
    inspector_obj = shipping_obj = report_obj = notices_obj = None
    notices_txt = None
    for path in resources.iterdir():
        if path.name in base:
            continue
        if path.name == A2_RESOURCE_NAME and a2_pins is not None:
            require(path.is_dir() and not path.is_symlink(),
                    f"{fmt}: invalid {A2_RESOURCE_NAME} directory")
            valid = True
        else:
            require(path.is_file() and not path.is_symlink(), f"unexpected distribution resource: {path}")
            valid = None
        if path.name in records:
            obj = read_record(path)
            if path == inspector:
                inspector_obj = obj
            elif path == shipping:
                shipping_obj = obj
            elif path == report:
                report_obj = obj
            elif path.name == "ThirdPartyNotices.json":
                notices_obj = obj
            if path == shipping:
                require(obj.get("control_manifest_sha256") == gate.package_sha256(inspector),
                        f"{fmt}: stale control manifest digest")
            valid = all(type(obj.get(key)) is type(value) and obj[key] == value
                        for key, value in records[path.name].items())
            if path.name == "ThirdPartyNotices.json":
                notices = obj.get("notices")
                sdks = obj.get("sdks")
                valid = valid and isinstance(sdks, list) and isinstance(obj.get("sdks_without_manifest"), list)
                valid = valid and isinstance(notices, list) and bool(notices)
                valid = valid and all(isinstance(item, dict) and item.get("name")
                                      and item.get("version") and item.get("license")
                                      and isinstance(item.get("license_text"), str)
                                      and bool(item["license_text"].strip())
                                      for item in notices)
        elif path.name == "ThirdPartyNotices.txt":
            text = path.read_text()
            notices_txt = text
            valid = (text.startswith(f"Third-party notices for {gate.NAME} ({fmt})\n\n")
                     and "This software includes the third-party components listed below." in text
                     and text.endswith("\n") and len(text) >= 128)
        elif path.name == "AppIcon.icns" and fmt != "AAX":
            data = path.read_bytes()
            valid = len(data) >= 16 and data[:4] == b"icns" and int.from_bytes(data[4:8], "big") == len(data)
            offset = 8
            seen = seen_png = False
            png = True
            while valid and offset < len(data):
                valid = offset + 8 <= len(data)
                if not valid:
                    break
                tag = data[offset:offset + 4]
                length = int.from_bytes(data[offset + 4:offset + 8], "big")
                valid = length > 8 and offset + length <= len(data)
                if valid:
                    payload = data[offset + 8:offset + length]
                    valid = tag in ICNS_PNG_TYPES | ICNS_LEGACY_TYPES | ICNS_INFO_TYPES
                    if valid and tag in ICNS_PNG_TYPES:
                        seen_png = True
                        valid = (payload.startswith(b"\x89PNG\r\n\x1a\n")
                                 and _valid_png(payload, ICNS_PNG_SIZES[tag]))
                        png = png and valid
                    elif valid and tag in ICNS_INFO_TYPES:
                        try:
                            valid = isinstance(plistlib.loads(payload), dict)
                        except (plistlib.InvalidFileException, ValueError, TypeError):
                            valid = False
                    elif valid and tag in ICNS_LEGACY_TYPES:
                        valid = _valid_argb(payload, 16 if tag == b"ic04" else 32)
                offset += length
                seen = True
            valid = valid and seen and seen_png and png and offset == len(data)
        elif path.name != A2_RESOURCE_NAME or a2_pins is None:
            raise ValueError(f"unexpected distribution resource: {path}")
        require(valid, f"invalid generated resource: {path}")
        if expected_generated is not None and path.name in expected_generated:
            require(path.read_bytes() == expected_generated[path.name],
                    f"{fmt}: generated resource differs from governed output")
    require(isinstance(notices_obj, dict) and isinstance(notices_txt, str)
            and notices_txt == _third_party_notices_text(notices_obj),
            f"{fmt}: third-party notice JSON/TXT mismatch")
    require(isinstance(inspector_obj, dict) and isinstance(inspector_obj.get("capabilities"), list),
            f"{fmt}: missing production capability declarations")
    require(isinstance(shipping_obj, dict)
            and type(shipping_obj.get("capability_count")) is int
            and shipping_obj["capability_count"] == len(inspector_obj["capabilities"]),
            f"{fmt}: inconsistent production capability count")
    require(isinstance(report_obj, dict), f"{fmt}: missing shipping report")
    if executable is not None:
        artifact_executable = report_executable or executable
        require(Path(report_obj.get("artifact", "")).resolve() == artifact_executable.resolve()
                and type(report_obj.get("artifact_size_bytes")) is int
                and report_obj["artifact_size_bytes"] == executable.stat().st_size
                and report_obj.get("symbol_scanner") == "nm"
                and report_obj.get("dependency_scanner") == "otool"
                and report_obj.get("architecture_scanner") == "lipo"
                and type(report_obj.get("packaged_dependency_binaries_scanned")) is int
                and report_obj["packaged_dependency_binaries_scanned"] >= 1,
                f"{fmt}: shipping report is not bound to the governed executable")
        inspector_digest = gate.package_sha256(inspector)
        shipping_digest = gate.package_sha256(shipping)
        markers = (
            "PULP_CONTROL_PROFILE_PRODUCTION_STRIPPED_V1",
            f"PULP_CONTROL_MANIFEST_SHA256_{inspector_digest}_V1",
            f"PULP_CONTROL_SHIPPING_SHA256_{shipping_digest}_V1",
            f"PULP_CONTROL_ARTIFACT_FORMAT_{_shipping_marker(control_fmt)}_V1",
            "PULP_CONTROL_ARTIFACT_PLATFORM_DARWIN_V1",
            "PULP_CONTROL_ARTIFACT_ARCH_ARM64_V1",
        )
        data = executable.read_bytes()
        require(all(marker.encode("ascii") in data for marker in markers),
                f"{fmt}: shipping manifest identity markers are absent from executable")
        if shipping_checker is not None:
            check_shipping_report(resources, fmt, executable, artifact_executable, shipping_checker)


def check_distribution_resources(resources, fmt, executable=None, expected_generated=None,
                                 report_executable=None, shipping_checker=None, a2_pins=None):
    check_generated_resources(resources, fmt, executable, expected_generated, report_executable,
                              shipping_checker, a2_pins)
    names = os.listdir(resources)
    for label in ("LICENSE", "upstream-source.json", "ModelNotices"):
        require([name for name in names if name.casefold() == label.casefold()] == [label],
                f"missing or ambiguous distribution resource: {label}")
    notices = resources / "ModelNotices"
    expected = {Path(name).name for name in DISTRIBUTION_RESOURCES if name.startswith("ModelNotices/")}
    require(not notices.is_symlink() and notices.is_dir() and set(os.listdir(notices)) == expected,
            "missing or unexpected distribution resource in ModelNotices")
    for name, original in DISTRIBUTION_RESOURCES.items():
        target = resources / name
        require(not target.is_symlink() and target.is_file() and target.read_bytes() == (SOURCE / original).read_bytes(),
                f"missing or changed distribution resource: {name}")


def read_a2_pins(args):
    """Read and independently authenticate the optional A2 approval manifest."""
    fields = ("a2_calibration_manifest", "a2_calibration_manifest_sha256",
              "a2_calibration_provider_build")
    supplied = [getattr(args, field, "") for field in fields]
    if not any(supplied):
        return None, None
    require(all(supplied), "A2 calibration requires manifest, manifest SHA-256, and provider build")
    manifest_input = Path(supplied[0])
    require(manifest_input.is_absolute() and manifest_input.name not in ("", ".", ".."),
            "A2 calibration manifest must be an absolute file path")
    require(A2_SHA256.fullmatch(supplied[1]),
            "A2 calibration requires a lowercase manifest SHA-256")
    require(A2_BUILD_ID.fullmatch(supplied[2]),
            "A2 calibration requires a valid provider build pin")
    require(manifest_input.is_file() and not manifest_input.is_symlink(),
            f"A2 calibration manifest is not a regular file: {manifest_input}")
    manifest = manifest_input.resolve(strict=True)
    info = manifest.stat()
    require(info.st_nlink == 1, f"A2 calibration manifest is aliased: {manifest}")
    with a2_open_directory(str(manifest.parent)) as parent:
        with a2_open_file(parent, manifest.name) as (source, info):
            require(info.st_nlink == 1, f"A2 calibration manifest is aliased: {manifest}")
            data = source.read()
    digest = hashlib.sha256(data).hexdigest()
    require(digest == supplied[1], "A2 calibration manifest SHA-256 mismatch")
    pins = a2_approval_pins(data, args.sdk, supplied[2])
    a2_require_release_pair(release_version(args), pins)
    provenance = {
        "manifest_name": manifest.name,
        "manifest_sha256": digest,
        "sdk_version": args.sdk,
        "provider_build": supplied[2],
        "records": [{"filename": name, "sha256": pins[name]} for name in sorted(pins)],
    }
    return pins, provenance


def check_a2_resources(resources, fmt, pins):
    """Validate opaque A2 records and return their deterministic inventory."""
    path = resources / A2_RESOURCE_NAME
    require(path.name == A2_RESOURCE_NAME and path.is_dir() and not path.is_symlink(),
            f"{fmt}: missing or invalid {A2_RESOURCE_NAME} directory")
    for name in os.listdir(path):
        target = path / name
        require(not target.is_symlink(), f"{fmt}: aliased A2 calibration record: {name}")
    a2_check_resources(path, pins, complete=True, check_hashes=True)
    inventory = []
    records = {}
    names = os.listdir(path)
    require(len(names) == len(set(names)), f"{fmt}: ambiguous {A2_RESOURCE_NAME} inventory")
    for name in sorted(pins):
        target = path / name
        require(target.is_file() and not target.is_symlink(),
                f"{fmt}: missing or aliased A2 calibration record: {name}")
        info = target.stat()
        require(info.st_nlink == 1, f"{fmt}: aliased A2 calibration record: {name}")
        data = target.read_bytes()
        digest = hashlib.sha256(data).hexdigest()
        require(digest == pins[name], f"{fmt}: record SHA-256 mismatch in {path}: {name}")
        records[name] = data
        inventory.append({"filename": name, "sha256": digest, "size_bytes": len(data)})
    return inventory, records


def a2_calibration_receipt(args, sdk, provenance, inventories):
    """Bind the verified observations to the five staged inventories."""
    receipt = {
        "schema": gate.A2_CALIBRATION_RECEIPT_SCHEMA,
        "timing_manifest_sha256": args.a2_timing_manifest_sha256,
        "dawn_revision": sdk.runtime_pins["dawn"]["commit"],
        "sdk_version": provenance["sdk_version"],
        "provider_build": provenance["provider_build"],
        "manifest_name": provenance["manifest_name"],
        "manifest_sha256": provenance["manifest_sha256"],
        "source_commit": args.source,
        "pulp_commit": args.pulp,
        "vellum_version": args.vellum_version,
        "sdk_archive_sha256": sdk.sdk_hash,
        "vellum_archive_sha256": sdk.vellum_hash,
        "interpretation": gate.A2_CALIBRATION_INTERPRETATION,
        "records": provenance["records"],
        "formats": [{"format": fmt, "resource_path": f"{relative}/Contents/Resources/{A2_RESOURCE_NAME}",
                     "records": inventories[fmt]}
                    for relative, fmt in gate.BUNDLES.items()],
    }
    return (json.dumps(receipt, indent=2, sort_keys=True) + "\n").encode("utf-8")


def check_au_registration(bundle, *, release_version=gate.VERSION):
    info = gate.read_info_plist(bundle / "Contents/Info.plist")
    require(not any(key.startswith(("AudioComponents-", "AudioComponents~")) for key in info),
            "unexpected qualified AUv2 registration")
    units = info.get("AudioComponents")
    require(info.get("CFBundlePackageType") == "BNDL" and isinstance(units, list)
            and len(units) == 1 and isinstance(units[0], dict), "expected one AUv2 registration")
    unit = units[0]
    major, minor, patch = (int(part) for part in release_version.split("."))
    # Pulp encodes Audio Unit versions as major*65536 + minor*256 + patch.
    au_version = major * 65536 + minor * 256 + patch
    require(unit.get("type") == "aufx" and unit.get("subtype") == "TnPv"
            and unit.get("manufacturer") == "Gnrs" and unit.get("factoryFunction") == "Tone3000NativeAUFactory"
            and type(unit.get("version")) is int and unit["version"] == au_version
            and unit.get("sandboxSafe") is True, "incorrect AUv2 registration")


def check_bundle_inventory(bundle, fmt, provider_name):
    root_entries = list(bundle.iterdir())
    require(len(root_entries) == 1 and root_entries[0].name == "Contents"
            and root_entries[0].is_dir() and not root_entries[0].is_symlink(),
            f"{fmt}: unexpected bundle root inventory")
    contents = bundle / "Contents"
    allowed = {"Info.plist", "MacOS", "Resources"}
    if fmt in ("AU", "VST3", "CLAP"):
        allowed.add("PkgInfo")
    if fmt == "AAX":
        allowed.update(("PkgInfo", "Factory Presets"))
    actual = {path.name for path in contents.iterdir()}
    require(actual <= allowed, f"{fmt}: unexpected bundle inventory member")
    if fmt in ("AU", "VST3", "CLAP"):
        pkginfo = contents / "PkgInfo"
        require(pkginfo.is_file() and pkginfo.read_bytes() == b"BNDL????\n",
                f"{fmt}: missing or invalid PkgInfo")
    if fmt == "AAX":
        pkginfo = contents / "PkgInfo"
        presets = contents / "Factory Presets"
        require(pkginfo.is_file() and pkginfo.read_bytes() == b"TDMwPTul\n"
                and presets.is_dir() and not any(presets.iterdir()),
                "AAX: missing or invalid PkgInfo or Factory Presets")
    macos = contents / "MacOS"
    require({path.name for path in macos.iterdir()} == {gate.NAME, provider_name},
            f"{fmt}: unexpected bundle code inventory")


def governed_generated_resources(build_root, fmt):
    control_fmt = "AUv2" if fmt == "AU" else fmt
    names = {
        "ThirdPartyNotices.json": build_root / "pulp-notices" / f"Tone3000Native_{fmt}" / "ThirdPartyNotices.json",
        "ThirdPartyNotices.txt": build_root / "pulp-notices" / f"Tone3000Native_{fmt}" / "ThirdPartyNotices.txt",
        f"Tone3000Native.{control_fmt}.control-shipping.json":
            build_root / "pulp-control-shipping-manifests" / f"Tone3000Native.{control_fmt}.control-shipping.json",
        "Tone3000Native.inspector-capabilities.json":
            build_root / "pulp-inspector-manifests" / "Tone3000Native.json",
    }
    if fmt != "AAX":
        names["AppIcon.icns"] = build_root / "pulp_icons" / f"Tone3000Native_{fmt}" / "AppIcon.icns"
    result = {}
    for name, path in names.items():
        require(path.is_file() and not path.is_symlink(),
                f"{fmt}: missing governed generated resource: {path}")
        result[name] = path.read_bytes()
    return result


def check_build_tree(bundle, fmt):
    for path in (bundle, *bundle.rglob("*")):
        info = path.lstat()
        require(not path.name.startswith("._") and not path.is_symlink(),
                f"unexpected link or AppleDouble member: {path}")
        if stat.S_ISDIR(info.st_mode):
            require(any(path.iterdir()) or (fmt == "AAX" and path == bundle / "Contents/Factory Presets"),
                    f"unexpected empty directory: {path}")
            allowed = (0o755,)
        else:
            require(stat.S_ISREG(info.st_mode) and info.st_nlink == 1, f"expected regular file: {path}")
            allowed = (0o444, 0o555, 0o644, 0o755)
        require(stat.S_IMODE(info.st_mode) in allowed, f"unsupported build mode: {path}")


def publish_stage(root, destination):
    # Darwin renamex_np with RENAME_EXCL and RENAME_NOFOLLOW_ANY. A late empty
    # destination must never be overwritten, even between a check and rename.
    libc = ctypes.CDLL(None, use_errno=True)
    if libc.renamex_np(os.fsencode(root), os.fsencode(destination), 0x04 | 0x10):
        error = ctypes.get_errno()
        raise OSError(error, os.strerror(error), str(destination))


def rollback_publication(destination, source, identity):
    try:
        if not os.path.samestat(identity, destination.lstat()):
            return
    except FileNotFoundError:
        return

    # Darwin's exclusive rename cannot condition the move on the source inode.
    # Recheck in a private directory *outside* automatic scratch cleanup. If
    # another writer also wins the restore race, leave its item here intact.
    recovery = Path(tempfile.mkdtemp(prefix=".tone3000-stage-recovery-", dir=destination.parent))
    moved = recovery / source.name
    try:
        try:
            publish_stage(destination, moved)
        except FileNotFoundError:
            return
        target = source if os.path.samestat(identity, moved.lstat()) else destination
        try:
            publish_stage(moved, target)
        except OSError as error:
            raise OSError(f"cannot restore {target} during rollback, retained {moved}: {error}") from error
    finally:
        if not os.path.lexists(moved):
            recovery.rmdir()


def publish_calibrated_stage(root, destination, receipt, receipt_destination):
    temporary = root.parent / "staging-receipt.json"
    # Keep both inodes open through verification and rollback so an unlink
    # followed by inode reuse cannot make a replacement look like our output.
    with a2_open_directory(root) as directory, temporary.open("xb") as stream, ExitStack() as rollback:
        stream.write(receipt)
        stream.flush()
        payload = os.fstat(directory)
        record = os.fstat(stream.fileno())
        require(temporary.read_bytes() == receipt and os.path.samestat(record, temporary.lstat()),
                "A2 calibration receipt changed during temporary write")
        publish_stage(root, destination)
        rollback.callback(rollback_publication, destination, root, payload)
        publish_stage(temporary, receipt_destination)
        rollback.callback(rollback_publication, receipt_destination, temporary, record)
        require(os.path.samestat(record, receipt_destination.lstat())
                and gate._pinned_a2_receipt_bytes(receipt_destination) == receipt
                and os.path.samestat(record, receipt_destination.lstat()),
                "A2 calibration receipt changed during write")
        require(os.path.samestat(payload, destination.lstat()), "staged payload replaced during publication")
        rollback.pop_all()


def write_staged_record(path, data):
    mode = stat.S_IMODE(path.stat().st_mode)
    path.chmod(mode | stat.S_IWUSR)
    try:
        path.write_bytes(data)
    finally:
        path.chmod(mode)


def stage(args):
    version = release_version(args)
    destination = args.stage.parent.resolve(strict=True) / args.stage.name
    require(not os.path.lexists(destination), f"staging output already exists: {destination}")
    a2_pins, a2_provenance = read_a2_pins(args)
    preview = gate.preview_requested(args)
    require(not preview or a2_pins is None, "preview cannot stage timing approvals")
    preview_pins = preview_records.manifest(args, preview)
    timing = timing_gate.approved_timing(args, a2_pins is not None)
    receipt_destination = destination.with_name(destination.name + ".a2-calibration-receipt.json")
    if a2_pins is not None:
        require(not os.path.lexists(receipt_destination),
                f"A2 calibration receipt already exists: {receipt_destination}")
    builds = {path: (args.build if fmt == "Standalone" else args.build / fmt) / path.name
              for path, fmt in gate.BUNDLES.items()}
    for original in (SOURCE, args.build, args.pulp_source, args.sdk_prefix, *builds.values()):
        # Compare identities because macOS may resolve alternate letter casing to the same directory.
        require(not any(parent.samefile(original) for parent in destination.parents),
                f"staging output may not change an input tree: {original}")
    client = verify_build_configuration(args)
    checksums = governed_checksums(args, builds)
    sdk = verify_sdk(args)
    shipping_checker = args.sdk_prefix / "lib/cmake/Pulp/check_control_shipping_artifact.cmake"
    require(shipping_checker.is_file() and not shipping_checker.is_symlink(),
            f"missing shipping artifact checker: {shipping_checker}")
    name = sdk.provider_name
    a2_inventories = {}
    # Move the copies into place only after all five records have passed.
    with tempfile.TemporaryDirectory(prefix=".tone3000-stage-", dir=destination.parent) as scratch:
        root = Path(scratch) / "payload"
        for relative, fmt in gate.BUNDLES.items():
            bundle = builds[relative]
            require(bundle.is_dir() and not bundle.is_symlink(), f"missing build bundle: {bundle}")
            source_identity = gate.expansion_identity(bundle)
            check_build_tree(bundle, fmt)
            shutil.copytree(bundle, root / relative, symlinks=True)
            require(source_identity == gate.expansion_identity(bundle),
                    f"{fmt}: source bundle changed during staging")
        # Close over all five copies before inspecting any of them. A later
        # format's tool invocation cannot silently change an earlier bundle.
        before = gate.expansion_identity(root)
        original_files = {path: path.read_bytes() for path, identity in before.items()
                          if stat.S_ISREG(identity[2])}
        records = {}
        for relative, fmt in gate.BUNDLES.items():
            copy = root / relative
            binaries = copy / "Contents/MacOS"
            expected_code = (binaries / gate.NAME, binaries / name)
            for path in copy.rglob("*"):
                require(not path.is_symlink() and not path.name.startswith("._"),
                        f"unexpected link or AppleDouble member: {path}")
                require(path.name.casefold() not in gate.PACE_NAMES, f"unexpected PACE material: {path}")
                if path.is_file():
                    data = path.read_bytes()
                    require(not gate.FORBIDDEN.search(data), f"forbidden marker: {path}")
                    if path not in expected_code:
                        require(binaries not in path.parents and (path.stat().st_mode & 0o111) == 0
                                and data[:4] not in MACH_HEADERS, f"unexpected nested code: {path}")
            if version == gate.VERSION:
                gate.check_bundle_identity(copy, fmt)
            else:
                gate.check_bundle_identity(copy, fmt, release_version=version)
            if fmt == "AU":
                check_au_registration(copy, release_version=version)
            image = expected_code[0].read_bytes()
            require(hashlib.sha256(image).hexdigest() == checksums[fmt],
                    f"{fmt}: executable differs from the governed build")
            check_catalog_client(image, fmt, client)
            source_executable = builds[relative] / "Contents/MacOS" / gate.NAME
            expected_generated = governed_generated_resources(args.build, fmt)
            check_distribution_resources(copy / "Contents/Resources", fmt,
                                         copy / "Contents/MacOS" / gate.NAME,
                                         expected_generated, report_executable=source_executable,
                                         shipping_checker=shipping_checker,
                                         a2_pins=preview_pins if preview else a2_pins)
            if preview:
                preview_records.check_files(copy / "Contents/Resources", preview_pins)
            if a2_pins is not None:
                a2_inventories[fmt], raw = check_a2_resources(copy / "Contents/Resources", fmt, a2_pins)
                timing_gate.verify_linked_table(
                    copy / "Contents/MacOS" / gate.NAME, timing, a2_provenance["manifest_sha256"],
                    args.sdk, args.a2_calibration_provider_build, a2_pins, raw, args.pulp,
                    sdk.runtime_pins["dawn"]["commit"])
            else:
                gate.check_uncalibrated_executable(
                    expected_code[0], preview_manifest_sha256=args.preview_manifest_sha256 if preview else None)
            path = copy / "Contents/Resources/pulp-build-info.json"
            record = read_record(path)
            require(gate.provider_path(copy, fmt, record, name).read_bytes() == sdk.provider_bytes,
                    f"Vellum provider differs from verified SDK in {copy}")
            check_bundle_inventory(copy, fmt, name)
            for code in (copy, *expected_code):
                check_unsigned(code)
            require(before == gate.expansion_identity(root), "staged payload changed during signature checks")
            require(json.dumps(record["runtime_pins"], sort_keys=True) == json.dumps(sdk.runtime_pins, sort_keys=True),
                    f"{fmt}: runtime pins differ from verified SDK")
            # Older SDKs omit these fields. Newer ones emit null for unknown identities.
            enriched = False
            for key, value in (("archive_sha256", sdk.sdk_hash),
                               ("vellum_version", args.vellum_version),
                               ("vellum_archive_sha256", sdk.vellum_hash)):
                if record["pulp_sdk"].get(key) is None:
                    record["pulp_sdk"][key] = value
                    enriched = True
            if version == gate.VERSION:
                gate.check_build_info(record, fmt, args, sdk.sdk_hash, sdk.vellum_hash)
            else:
                gate.check_build_info(record, fmt, args, sdk.sdk_hash, sdk.vellum_hash,
                                      release_version=version)
            serialized = (json.dumps(record, indent=2) + "\n").encode("utf-8")
            require(not gate.FORBIDDEN.search(serialized), f"forbidden marker in serialized record: {path}")
            records[path] = serialized if enriched else path.read_bytes()
        for path, data in records.items():
            if data != path.read_bytes():
                write_staged_record(path, data)
        after_enrichment = gate.expansion_identity(root)
        require(set(after_enrichment) == set(before), "staged payload changed during enrichment")
        for path, original in before.items():
            current = after_enrichment[path]
            if path in records:
                require(current[:4] == original[:4] and path.read_bytes() == records[path],
                        "intended build-info enrichment changed unexpectedly")
            else:
                require(current == original, "payload changed during enrichment")
                if stat.S_ISREG(current[2]):
                    require(path.read_bytes() == original_files[path], "payload changed during enrichment")
        before = after_enrichment
        for relative, fmt in gate.BUNDLES.items():
            contents = root / relative / "Contents"
            binaries = contents / "MacOS"
            path = contents / "Resources/pulp-build-info.json"
            require(gate.package_sha256(binaries / gate.NAME) == checksums[fmt]
                    and (binaries / name).read_bytes() == sdk.provider_bytes
                    and path.read_bytes() == records[path], f"{fmt}: staged payload changed before BOM preflight")
        if version == gate.VERSION:
            preflight_bom(root)
        else:
            preflight_bom(root, version)
        after = gate.expansion_identity(root)
        # pkgbuild and pkgutil create their own siblings of the payload.
        del before[root.parent], after[root.parent]
        require(before == after, "staged payload changed during BOM preflight")
        receipt = None
        # Keep temporary material inside our private scratch tree. Both
        # publications are exclusive, even if another preparation races us.
        if a2_pins is not None:
            receipt = a2_calibration_receipt(args, sdk, a2_provenance, a2_inventories)
            publish_calibrated_stage(root, destination, receipt, receipt_destination)
        else:
            publish_stage(root, destination)
    if receipt is not None:
        print(f"A2 calibration receipt: {receipt_destination} ({hashlib.sha256(receipt).hexdigest()})")
    print(f"Staged {len(gate.BUNDLES)} bundles for signing: {destination}")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    add_sdk_arguments(parser)
    timing_gate.add_arguments(parser)
    parser.add_argument("--build", type=Path, required=True, help="fresh governed Release build")
    parser.add_argument("--build-checksums", type=Path, required=True, help="governed build executable checksums")
    parser.add_argument("--build-checksums-sha256", required=True, help="independently retained checksum file digest")
    parser.add_argument("--stage", type=Path, required=True, help="new output directory")
    gate.add_preview_arguments(parser)
    parser.add_argument("--release-version", action="append", choices=gate.RELEASE_VERSIONS,
                        help="bundle and package version (defaults to the v0.0.4 gate version)")
    parser.add_argument("--a2-calibration-manifest", type=Path,
                        help="absolute approved A2 calibration manifest")
    parser.add_argument("--a2-calibration-manifest-sha256",
                        help="independently retained SHA-256 of the A2 manifest")
    parser.add_argument("--a2-calibration-provider-build",
                        help="approved A2 provider build ID")
    try:
        stage(gate.release_args(parser, argv))
    except (OSError, ValueError, KeyError, TypeError, plistlib.InvalidFileException,
            tarfile.TarError, EOFError, subprocess.CalledProcessError) as error:
        sys.exit(f"FAIL: {error}")


if __name__ == "__main__":
    main()
