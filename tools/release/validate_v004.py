"""Read-only macOS installer checks for signed, stapled TONE3000 releases."""
import argparse
from contextlib import nullcontext
import hashlib
import io
import json
import math
import mmap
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
import unicodedata
from urllib.parse import quote
import xml.etree.ElementTree as ET
from pathlib import Path
from typing import NamedTuple
from xml.parsers.expat import ExpatError

if __name__ == "__main__":
    sys.dont_write_bytecode = True

import a2_release_timing as timing_gate
import preview_records

NAME = "TONE3000 Native Preview"
INSTALLER_SCHEMA = "tone3000.installer-validation.v2"
TARGET = "Tone3000Native"
BUNDLE_ID = "com.generouscorp.tone3000.preview"
VERSION = "0.0.4"
RELEASE_VERSIONS = ("0.0.4", "0.0.5")
HEX64 = re.compile(r"[0-9a-f]{64}")
RELEASE_VERSION = re.compile(r"(?:0|[1-9][0-9]*)(?:\.(?:0|[1-9][0-9]*)){2}")
# Inspected macOS arm64 SDKs from 1.313.0 through 1.315.0 contain development reload hooks.
# 1.316.0 through 1.320.0 predate the A1 precision and calibrated realtime A2 release gates.
HELD_SDK_VERSIONS = {
    "1.309.0", "1.310.0", "1.311.0", "1.312.0", "1.313.0", "1.314.0",
    "1.314.1", "1.315.0", "1.316.0", "1.317.0", "1.318.0", "1.319.0", "1.320.0",
}
HELD_SDK_ARCHIVE_SHA256 = frozenset({
    "6c792063343954555111e64afd88d8c7199a11a7bbfe3447460746793eea7532",  # 1.313.0 macOS arm64
    "e299ed1b8829f69ea34f3f18d14bd980b9c23766cda57e0ee2626822092c5ad9",  # 1.314.0 macOS arm64
    "c04dbae12f9f8ef961101a8835a930eb056aee3ef7b924d7a1242ff79c8d9d2e",  # 1.314.1 macOS arm64
    "a49b7645b0ebf109bb6705f8f8c0464b12b09167841e4f5a80410cbd5f62ed50",  # 1.315.0 macOS arm64
    "7c5a5f2c3a2ff05ebe037586f76ac967ba5624e168456e5e8f1df4ea12ca3fdc",  # 1.316.0 macOS arm64
    "1e0cb1621e52b3e331ce1e138ed558a8c07481e582a589500b1a8dfb5280a406",  # 1.317.0 macOS arm64
    "b5ec0380491de70abaebb54f9d39ad5b7c513cead557977d84467c77858830be",  # 1.318.0 macOS arm64
    "345f6f49787806f93ee887b339220e9322266afdf10b85db0eda626fcca10fac",  # 1.319.0 macOS arm64
    "fed648cea434423c072c1001e3a9b9f7bb7e38090e9ddc46fe4007a3ad9ec9a5",  # 1.320.0 macOS arm64, diagnostic audit
})
BUNDLES = {
    Path(f"Applications/{NAME}.app"): "Standalone",
    Path(f"Library/Audio/Plug-Ins/Components/{NAME}.component"): "AU",
    Path(f"Library/Audio/Plug-Ins/VST3/{NAME}.vst3"): "VST3",
    Path(f"Library/Audio/Plug-Ins/CLAP/{NAME}.clap"): "CLAP",
    Path(f"Library/Application Support/Avid/Audio/Plug-Ins/{NAME}.aaxplugin"): "AAX",
}
PACKAGE_TYPES = {"Standalone": "APPL", "AU": "BNDL", "VST3": "BNDL", "CLAP": "BNDL", "AAX": "TDMw"}
# Byte checks for Pulp tracing-off, reload-ship, bridge-exec-off and dev-env-off.
# Keep the separate Pulp scanner for demangled symbols and linked dependencies.
FORBIDDEN = re.compile(
    rb"PULP_TRACING_COMPILED_IN__DO_NOT_SHIP|PERFETTO_TRACK_EVENT|watcher_loop|PULP_RELOAD_DEV_WATCHER_ACTIVE|"
    rb"register_platform_services_exec_api|execAsync|PULP_DEV_HOT_RELOAD|PULP_RELOAD_LOGIC_PATH|"
    rb"resolve_logic_path|PULP_SKP_CAPTURE_DIR|PULP_TEST_POINTER_DRAG|PULP_PARTIAL_RENDERING_DEBUG|"
    rb"PULP_PARTIAL_REPAINT|PULP_TEST_FORCE_WIN_FRAME_TIMER_FAILURE|PULP_EMBED_GPU_FRAME_STAT|"
    rb"FORGE_MODULAR_TEST_PROMPT|SC_GPU"
)
# FORBIDDEN is an alternation of literal byte strings. Preserve partial matches across reads.
MARKER_OVERLAP = max(map(len, FORBIDDEN.pattern.split(b"|"))) - 1
WRAPTOOL = "/Applications/PACEAntiPiracy/Eden/Fusion/bin/wraptool"
PROVIDER = "libvellum-skia-dawn-provider-*.dylib"
PACE_BUNDLE = Path("Contents/__Pace_Eden.bundle")
PACE_LINK = Path("Contents/Resources/__Pace_Eden/Signatures/codesign.dsig")
PACE_SIGNATURE = PACE_BUNDLE / "Contents/Resources/Signatures/codesign.dsig"
PACE_ID = "com.paceap.eden.dsig.bundle"
PACE_BINARY = PACE_BUNDLE / "Contents/MacOS/__Pace_Eden"
PACE_ENTRIES = {PACE_BUNDLE, PACE_BINARY, PACE_LINK.parents[1], PACE_LINK.parent, PACE_LINK,
                PACE_SIGNATURE.parent, PACE_SIGNATURE}
PACE_NAMES = {entry.name.casefold() for entry in PACE_ENTRIES}
A2_CALIBRATION_RECEIPT_SCHEMA = "tone3000.a2-calibration-staging-receipt.v2"
A2_CALIBRATION_INTERPRETATION = "calibration and measured timing verified"
A2_CALIBRATION_RECEIPT_MAX_BYTES = 16 * 1024 * 1024
RESOURCE_DISTRIBUTION_FILES = frozenset({
    "LICENSE", "upstream-source.json", "ModelNotices", "pulp-build-info.json",
    "ThirdPartyNotices.json", "ThirdPartyNotices.txt", "Tone3000Native.inspector-capabilities.json",
})
MODEL_NOTICE_FILES = frozenset({
    "NeuralAmpModelerCore.txt", "NAM-A2-License.txt", "NAM-A2-Notice.txt",
    "QRCodeGenerator.txt", "nlohmann-json.txt", "audio-dsp-tools-resampling.txt",
    "lucide.txt", "RobotoMono.txt", "Eigen-COPYING.APACHE.txt",
    "Eigen-COPYING.BSD.txt", "Eigen-COPYING.MINPACK.txt", "Eigen-COPYING.MPL2.txt",
    "Eigen-COPYING.README.txt",
})
IDENTITY_QUALIFIERS = tuple(
    key + separator
    for key in ("CFBundleIdentifier", "CFBundleVersion", "CFBundleShortVersionString",
                "CFBundleExecutable", "CFBundlePackageType")
    for separator in ("-", "~")
)
INFO_PLIST_MAX_BYTES = 64 * 1024
INFO_PLIST_MAX_DEPTH = 32
INFO_PLIST_MAX_DICT_ENTRIES = 256
INFO_PLIST_MAX_ARRAY_LENGTH = 256
INFO_PLIST_MAX_NODES = 8192


def run(*command):
    if command[0] == WRAPTOOL:
        # The vendor prints account metadata. Keep it off both output streams,
        # and include stderr in the verdict rather than losing a warning.
        data = subprocess.check_output(command, stdin=subprocess.DEVNULL, stderr=subprocess.STDOUT)
        return data.decode("utf-8")
    return subprocess.check_output(command, text=True)


def require_sign_only(output):
    """Accept the non-verbose PACE verify report for this sign-only product."""
    error = "expected an unambiguous PACE sign-only verification"
    lines = [line for line in output.split("\n") if line]
    if lines and re.fullmatch(r"Using the default wraptool account for this operation: \S+", lines[0]):
        lines.pop(0)
    require(len(lines) >= 2 and lines[0] == "The digital signature was verified:"
            and lines[-1] == "The binary was signed, but not wrapped.", error)
    # A second verdict, failure or unknown line must not hide in the report.
    fields = {"Signature version", "Signer name", "Signer GUID", "Signer PublisherId",
              "Product name", "Product GUID", "Product AuthId", "Platform",
              "Signing system name", "Signing system release", "Signing system version",
              "Signing tool", "Date signed GMT", "Date Signed local"}
    for line in lines[1:-1]:
        name, colon, value = line.partition(":")
        require(colon and name.startswith("  ") and name[2:] in fields and value.isprintable(), error)
        fields.remove(name[2:])


def require(condition, message):
    if not condition:
        raise ValueError(message)


def unique_fields(pairs):
    obj = dict(pairs)
    require(len(obj) == len(pairs), "duplicate build-info field")
    return obj


def verified_archive_sha256(name, path, approved, snapshot=None):
    require(path.is_file() and path.stat().st_size > 0,
            f"{name} archive must be a nonempty file: {path}")
    digest = hashlib.sha256()
    with path.open("rb") as archive:
        for chunk in iter(lambda: archive.read(1024 * 1024), b""):
            digest.update(chunk)
            if snapshot is not None:
                snapshot.write(chunk)
    actual = digest.hexdigest()
    require(actual == approved,
            f"{name} archive SHA-256 mismatch for {path}: expected {approved}, got {actual}")
    print(f"PASS: {name} archive SHA-256 {actual}  {path}", file=sys.stderr)
    return actual


def bundle_identifier(fmt):
    return BUNDLE_ID if fmt == "Standalone" else f"{BUNDLE_ID}.{fmt.lower()}"


def walk_arm64_commands(stream, expected_kind, error, visit=None):
    """Check thin Mach-O framing without reading a whole executable or trusting declared sizes."""
    image_size = stream.seek(0, os.SEEK_END)
    stream.seek(0)
    header = stream.read(32)
    require(len(header) == 32, error)
    magic, cpu, subtype, kind, count, size = struct.unpack_from("<6I", header)
    require((magic, cpu, subtype, kind) == (0xfeedfacf, 0x0100000c, 0, expected_kind)
            and size % 8 == 0 and 0 < count * 8 <= size <= image_size - 32, error)
    pos, end = 32, 32 + size
    for _ in range(count):
        require(pos + 8 <= end, error)
        stream.seek(pos)
        command = stream.read(8)
        require(len(command) == 8, error)
        cmd, length = struct.unpack("<2I", command)
        require(length >= 8 and length % 8 == 0 and pos + length <= end, error)
        if visit is not None:
            visit(pos, cmd, length)
        pos += length
    require(pos == end, error)
    return end


def provider_digest(data):
    """Hash the arm64 provider bytes that Apple signing must preserve."""
    error = "invalid arm64 Vellum provider layout"
    linkedit = signature = None

    def inspect_command(pos, cmd, length):
        nonlocal linkedit, signature
        if cmd == 0x19:  # LC_SEGMENT_64
            require(length >= 72, error)
            if data[pos + 8:pos + 24] == b"__LINKEDIT".ljust(16, b"\0"):
                require(linkedit is None and length == 72, error)  # no sections
                linkedit = pos
        elif cmd == 0x1d:  # LC_CODE_SIGNATURE
            require(signature is None and length == 16, error)
            signature = pos

    end = walk_arm64_commands(io.BytesIO(data), 6, error, inspect_command)  # MH_DYLIB
    require(linkedit is not None and signature is not None and linkedit < signature, error)
    vmsize, fileoff, filesize = struct.unpack_from("<3Q", data, linkedit + 32)
    offset, length = struct.unpack_from("<2I", data, signature + 8)
    require(end <= fileoff <= offset < len(data) and offset + length == fileoff + filesize == len(data)
            and vmsize == (filesize + 16383) // 16384 * 16384, error)
    # Only the final signature and its three checked size fields vary with signing.
    # Verify the actual Developer ID signature separately, without modifying the file.
    view = memoryview(data)
    digest = hashlib.sha256(view[:linkedit + 32])
    digest.update(view[linkedit + 40:linkedit + 48])
    digest.update(view[linkedit + 56:signature + 12])
    digest.update(view[signature + 16:offset])
    return digest.digest()


def check_sdk_libraries(snapshot):
    """Scan link inputs in the hashed SDK itself, including objects discarded by the linker."""
    required = {"pulp-sdk/lib/libpulp-format-core.a", "pulp-sdk/lib/libpulp-gpu-audio.a"}
    seen = set()
    scanned = 0
    snapshot.seek(0)
    with tarfile.open(fileobj=snapshot, mode="r:gz") as archive:
        for entry in archive:
            name = entry.name
            key = unicodedata.normalize("NFD", name).casefold()
            parts = name.split("/")
            require(parts[0] == "pulp-sdk" and not {"", ".", ".."}.intersection(parts)
                    and name.isprintable() and "\\" not in name and ":" not in name
                    and key not in seen and not entry.linkname and entry.sparse is None
                    and entry.type in (tarfile.DIRTYPE, tarfile.REGTYPE, tarfile.AREGTYPE)
                    and entry.size >= 0 and (not entry.isdir() or entry.size == 0),
                    f"invalid or duplicate Pulp SDK member: {name!r}")
            seen.add(key)
            if not key.endswith((".a", ".dylib", ".o", ".so")):
                continue
            require(entry.isfile() and entry.size > 0, f"invalid Pulp SDK library: {name}")
            with archive.extractfile(entry) as source:
                tail = b""
                if name in required:
                    # The arm64 SDK ships ordinary ar archives, not thin references.
                    require(entry.size > 68 and source.read(8) == b"!<arch>\n",
                            f"invalid Pulp SDK library: {name}")
                    required.remove(name)
                for block in iter(lambda: source.read(1024 * 1024), b""):
                    data = tail + block
                    marker = FORBIDDEN.search(data)
                    if marker:
                        raise ValueError(f"forbidden marker {marker[0].decode()} in {name}")
                    tail = data[-MARKER_OVERLAP:]
            scanned += 1
        # tarfile can silently stop at the first damaged header or zero record.
        stream = archive.fileobj
        stream.seek(archive.offset)
        require(stream.read(1024) == bytes(1024)
                and not any(block.strip(b"\0") for block in iter(lambda: stream.read(65536), b"")),
                "incomplete Pulp SDK archive or trailing data")
    require(not required, f"missing Pulp SDK libraries: {sorted(required)}")
    print(f"PASS: checked {scanned} Pulp SDK library files for forbidden byte markers", file=sys.stderr)


def archive_provider(snapshot):
    snapshot.seek(0)
    result = None
    with tarfile.open(fileobj=snapshot, mode="r|gz") as archive:
        for member in archive:
            path = Path(member.name)
            if path.parent == Path("sdk/lib") and path.match(PROVIDER):
                require(result is None and member.isfile(), "expected one Vellum provider in SDK")
                with archive.extractfile(member) as source:
                    result = path.name, source.read()
    require(result is not None, "missing Vellum provider in SDK")
    return result


def check_build_info(record, fmt, args, sdk_hash, vellum_hash, *, release_version=VERSION):
    product, sdk, pins = record["product"], record["pulp_sdk"], record["runtime_pins"]["pulp"]
    build = record["build"]
    require(record["schema"] == "pulp.build-info.v1" and product["name"] == NAME
            and product.get("target") == TARGET
            and product["bundle_id"] == BUNDLE_ID and product["format"] == fmt
            and product["version"] == release_version and product["source_git_sha"] == args.source
            and product["source_git_dirty"] is False and build["type"] == "Release"
            and type(build.get("archs")) is list and build["archs"] == ["arm64"]
            and isinstance(build.get("min_os"), dict)
            and build["min_os"].get("platform") == "macos",
            f"{fmt}: dirty or mismatched product provenance")
    require(sdk["provenance_kind"] == "release" and pins["source_git_dirty"] is False
            and pins["build_type"] == "Release" and sdk["version"] == pins["sdk_version"] == args.sdk
            and sdk["source_git_sha"] == pins["source_git_sha"] == args.pulp
            and sdk["archive_sha256"] == sdk_hash
            and sdk["vellum_version"] == args.vellum_version
            and sdk["vellum_archive_sha256"] == vellum_hash,
            f"{fmt}: dirty or mismatched SDK/Vellum provenance")


class PlistDictionary(dict):
    def __setitem__(self, key, value):
        require(isinstance(key, str) and key not in self,
                "invalid or duplicate Info.plist key")
        require(len(self) < INFO_PLIST_MAX_DICT_ENTRIES,
                "Info.plist dictionary has too many entries")
        super().__setitem__(key, value)


def check_plist_limits(root):
    pending = [(root, 0)]
    nodes = 0
    while pending:
        value, depth = pending.pop()
        nodes += 1
        require(nodes <= INFO_PLIST_MAX_NODES, "Info.plist has too many values")
        require(depth <= INFO_PLIST_MAX_DEPTH, "Info.plist nesting is too deep")
        if isinstance(value, dict):
            require(len(value) <= INFO_PLIST_MAX_DICT_ENTRIES,
                    "Info.plist dictionary has too many entries")
            pending.extend((child, depth + 1) for child in value.values())
        elif isinstance(value, list):
            require(len(value) <= INFO_PLIST_MAX_ARRAY_LENGTH,
                    "Info.plist array is too long")
            pending.extend((child, depth + 1) for child in value)
        elif isinstance(value, float):
            require(math.isfinite(value), "Info.plist contains a non-finite real")


def same_plist(left, right):
    # Ordinary container equality treats True, 1 and 1.0 as interchangeable.
    if type(left) is not type(right):
        return False
    if isinstance(left, dict):
        return left.keys() == right.keys() and all(same_plist(left[k], right[k]) for k in left)
    if isinstance(left, list):
        return len(left) == len(right) and all(same_plist(a, b) for a, b in zip(left, right))
    if isinstance(left, float):
        return math.isfinite(left) and math.isfinite(right) and left == right
    return left == right


def read_info_plist(path):
    # A case-sensitive expansion must not leave conflicting files on a default Mac volume.
    names = [name for name in os.listdir(path.parent) if name.casefold() == "info.plist"]
    require(names == ["Info.plist"] and not path.is_symlink() and path.is_file(),
            f"expected a regular Info.plist at {path}")
    with path.open("rb") as source:
        data = source.read(INFO_PLIST_MAX_BYTES + 1)
    require(len(data) <= INFO_PLIST_MAX_BYTES,
            f"Info.plist exceeds {INFO_PLIST_MAX_BYTES} bytes at {path}")
    try:
        # Convert the same bounded bytes first so native parsing has its timeout
        # before plistlib allocates the object graph. The original is still parsed
        # below to preserve duplicate-key rejection and byte-sensitive agreement.
        converted = subprocess.run(["/usr/bin/plutil", "-convert", "binary1", "-o", "-", "-"],
                                   input=data, capture_output=True, check=True, timeout=5)
        converted_data = converted.stdout
        require(isinstance(converted_data, bytes) and len(converted_data) <= INFO_PLIST_MAX_BYTES,
                f"native Info.plist exceeds {INFO_PLIST_MAX_BYTES} bytes")
        info = plistlib.loads(data, dict_type=PlistDictionary)
        native = plistlib.loads(converted_data, fmt=plistlib.FMT_BINARY,
                                dict_type=PlistDictionary)
        check_plist_limits(info)
        check_plist_limits(native)
        require(same_plist(info, native), "plistlib and plutil disagree")
    except (subprocess.SubprocessError, plistlib.InvalidFileException, ExpatError,
            ValueError, TypeError, LookupError, OverflowError, EOFError, RecursionError) as error:
        raise ValueError(f"invalid Info.plist at {path}: {error}") from error
    require(isinstance(info, dict), f"expected an Info.plist dictionary at {path}")
    # A platform or device override can disagree with the unqualified identity.
    require(not any(key.startswith(IDENTITY_QUALIFIERS) for key in info),
            f"unexpected qualified Info.plist identity at {path}")
    return info


def check_bundle_identity(bundle, fmt, *, release_version=VERSION):
    contents = bundle / "Contents"
    info = read_info_plist(contents / "Info.plist")
    require(info.get("CFBundlePackageType") == PACKAGE_TYPES[fmt], f"{fmt}: missing or wrong package type")
    binary = contents / "MacOS" / NAME
    require(info["CFBundleIdentifier"] == bundle_identifier(fmt)
            and info["CFBundleVersion"] == info["CFBundleShortVersionString"] == release_version
            and info["CFBundleExecutable"] == NAME and binary.is_file()
            and os.access(binary, os.X_OK) and binary.stat().st_size > 0,
            f"{fmt}: wrong bundle identity, version or executable")
    # Staging validates the generated ICNS bytes. Also check the declaration
    # macOS uses to find them, including after packaging. AAX uses Pro Tools'
    # own icon for TDMw bundles.
    if fmt != "AAX":
        icons = {key: value for key, value in info.items() if key.startswith("CFBundleIcon")}
        icon = contents / "Resources/AppIcon.icns"
        require(icons == {"CFBundleIconFile": icon.name}
                and icon.is_file() and not icon.is_symlink() and icon.stat().st_size > 0,
                f"{fmt}: expected the bundle icon to resolve to Resources/AppIcon.icns")
    expected_kind = 2 if fmt == "Standalone" else 8  # MH_EXECUTE or MH_BUNDLE
    with binary.open("rb") as stream:
        walk_arm64_commands(stream, expected_kind, f"{fmt}: expected a thin arm64 Mach-O executable for this format")
        with mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as data:
            preview_records.check_distribution_image(data)


def provider_path(bundle, fmt, record, name):
    library = bundle / "Contents" / "MacOS" / name
    component = "Vellum::SkiaDawnProvider"
    declared = [(lib["component"], lib["file"]) for lib in record.get("bundled_runtime_libraries", [])
                if lib["component"] == component or Path(lib["file"]).match(PROVIDER)]
    require(declared == [(component, name)] and list(bundle.rglob(PROVIDER)) == [library] and library.is_file(),
            f"{fmt}: expected exactly one declared Vellum provider matching the SDK")
    return library


def check_bundle(bundle, fmt, args, sdk_hash, vellum_hash, provider, invoke, *, wrapped,
                 release_version=VERSION):
    check_bundle_identity(bundle, fmt, release_version=release_version)
    record = json.loads((bundle / "Contents/Resources/pulp-build-info.json").read_bytes(),
                        object_pairs_hook=unique_fields)
    check_build_info(record, fmt, args, sdk_hash, vellum_hash, release_version=release_version)

    name, digest = provider
    library = provider_path(bundle, fmt, record, name)
    require(provider_digest(library.read_bytes()) == digest, f"{fmt}: Vellum provider differs from SDK")

    requirement = (f'anchor apple generic and certificate leaf[subject.OU] = "{args.team}" '
                   'and certificate leaf[field.1.2.840.113635.100.6.1.13] exists')
    invoke("codesign", "--verify", "--strict", "--verbose=2", "-R=" + requirement, library)
    invoke("codesign", "--verify", "--deep", "--strict", "--verbose=2", "-R=" + requirement, bundle)
    if fmt == "AAX":
        if wrapped:
            invoke("codesign", "--verify", "--strict", "--verbose=2", "-R=" + requirement, bundle / PACE_BUNDLE)
            require_sign_only(invoke(WRAPTOOL, "verify", "--in", bundle))
        else:
            print("INFO: AAX is Apple-signed only (no PACE envelope)", file=sys.stderr)
    if fmt == "Standalone":
        invoke("spctl", "--assess", "--type", "execute", bundle)


def installer_components():
    # Pulp's single-product installer assigns one flat choice and receipt per format.
    components = {}
    for path, fmt in BUNDLES.items():
        suffix = "app" if fmt == "Standalone" else fmt.lower()
        choice = "tone3000-native-preview" if fmt == "Standalone" else f"plugin-0-{suffix}"
        components[choice] = (f"com.pulp.TONE3000.{choice}.pkg", f"{NAME}.{suffix}.pkg", path)
    return components


class InstallerTree(ET.TreeBuilder):
    # Installer comments are inert. Reject directives ElementTree normally drops.
    def __init__(self, name):
        super().__init__()
        self.name = name

    def doctype(self, *args):
        raise ValueError(f"unexpected {self.name} document type")

    def pi(self, *args):
        raise ValueError(f"unexpected {self.name} processing instruction")

    def start_ns(self, *args):
        raise ValueError(f"unexpected {self.name} namespace")


def parse_installer_xml(path):
    return ET.parse(path, parser=ET.XMLParser(target=InstallerTree(path.name))).getroot()


def check_distribution(root, *, release_version=VERSION):
    distribution = root / "Distribution"
    require(distribution.is_file() and not distribution.is_symlink(), "missing outer Distribution manifest")
    document = parse_installer_xml(distribution)
    require(document.tag == "installer-gui-script" and document.attrib == {"minSpecVersion": "2"}
            and not (document.text or "").strip()
            and all(node.tag in {"title", "organization", "options", "choices-outline", "choice", "pkg-ref"}
                    and not (node.tail or "").strip() for node in document),
            "unexpected outer Distribution root or directive")
    # Pulp's combined arm64 product has no JavaScript layer, custom resources
    # or conditional selections. Validate every node and attribute it emits.
    for tag, text, attributes in (
            ("title", f"TONE3000 {release_version}", {}),
            ("organization", "com.pulp", {}),
            ("options", "", {"customize": "always", "require-scripts": "false",
                             "hostArchitectures": "arm64"})):
        entries = document.findall(tag)
        require(len(entries) == 1 and not len(entries[0]) and entries[0].attrib == attributes
                and (entries[0].text or "") == text, f"unexpected outer Distribution {tag}")
    components = installer_components()
    outlines = document.findall("choices-outline")
    require(len(outlines) == 1 and not outlines[0].attrib and not "".join(outlines[0].itertext()).strip()
            and all(line.tag == "line" and not len(line) and set(line.attrib) == {"choice"}
                    for line in outlines[0])
            and sorted(line.get("choice", "") for line in outlines[0]) == sorted(components),
            "outer Distribution choices outline mismatch")
    choices = document.findall("choice")
    require(sorted(choice.get("id", "") for choice in choices) == sorted(components),
            "outer Distribution choice set mismatch")
    descriptions = {"AU": "Logic, GarageBand", "VST3": "Most DAWs", "CLAP": "REAPER, Bitwig",
                    "AAX": "Pro Tools", "Standalone": NAME}
    for choice in choices:
        key = choice.get("id")
        receipt, _, path = components[key]
        fmt = BUNDLES[path]
        require(choice.attrib == {"id": key, "title": NAME if fmt == "Standalone" else fmt,
                                  "description": descriptions[fmt]}
                and len(choice) == 1 and choice[0].tag == "pkg-ref"
                and choice[0].attrib == {"id": receipt} and not len(choice[0])
                and not "".join(choice.itertext()).strip(), "outer Distribution choice reference mismatch")

    packages = {receipt: (filename, path) for receipt, filename, path in components.values()}
    declarations = document.findall("pkg-ref")
    require(len(document.findall(".//pkg-ref")) == len(declarations) + len(choices),
            "unexpected nested Distribution reference")
    seen, metadata = set(), {}
    for ref in declarations:
        receipt = ref.get("id")
        require(receipt in packages, "unexpected outer Distribution receipt")
        filename, bundle = packages[receipt]
        target = (ref.text or "").strip()
        # productbuild emits a second metadata-only reference for each bundle.
        if not target:
            expected = {"path": str(bundle), "id": bundle_identifier(BUNDLES[bundle]),
                        "CFBundleVersion": release_version, "CFBundleShortVersionString": release_version}
            require(receipt not in metadata and ref.attrib == {"id": receipt}
                    and not "".join(ref.itertext()).strip() and len(ref) == 1
                    and ref[0].tag == "bundle-version" and not ref[0].attrib
                    and (len(ref[0]) == 1 or (BUNDLES[bundle] == "AAX" and len(ref[0]) == 2))
                    and all(item.tag == "bundle" and not len(item) for item in ref[0])
                    and ref[0][0].attrib == expected,
                    "outer Distribution metadata reference mismatch")
            # productbuild lists the nested PACE bundle after its parent AAX.
            pace = ref[0][1].attrib if len(ref[0]) == 2 else None
            if pace is not None:
                require(set(pace) == set(expected) and pace["id"] == PACE_ID
                        and pace["path"] == str(bundle / PACE_BUNDLE)
                        and all(value.strip() for value in pace.values()), "Distribution metadata for PACE mismatch")
            metadata[receipt] = pace
            continue
        require(receipt not in seen and not len(ref) and ref.get("version") == release_version
                and set(ref.attrib) == {"id", "version", "installKBytes", "updateKBytes"}
                and re.fullmatch(r"[1-9][0-9]*", ref.get("installKBytes")) and ref.get("updateKBytes") == "0"
                and ref.text == "#" + quote(filename),
                "outer Distribution component target or version mismatch")
        seen.add(receipt)
    require(seen == set(packages), "outer Distribution component set mismatch")
    require(set(metadata) == set(packages), "outer Distribution metadata set mismatch")
    return {filename: (receipt, path, metadata[receipt]) for receipt, filename, path in components.values()}


def check_bom_types(component, payload, paths, invoke):
    # A pathname-only listing cannot distinguish links from regular entries.
    # Require the root:wheel installation policy from pkgbuild. Unprivileged
    # pkgutil expansion does not reproduce the installed owner and group.
    entries = {".": payload, **{"./" + str(path.relative_to(payload)): path for path in paths}}
    for line in invoke("lsbom", "-p", "fmugl", component / "Bom").splitlines():
        fields = line.split("\t")
        require(len(fields) == 5 and re.fullmatch("[0-7]+", fields[1]), "malformed BOM entry")
        name, mode, uid, gid, target = fields
        require(uid == gid == "0", f"BOM ownership must be root:wheel: {name}")
        path = entries.pop(name, None)
        mode = int(mode, 8)
        require(path is not None and path.lstat().st_mode == mode
                and target == (os.readlink(path) if stat.S_ISLNK(mode) else ""),
                f"BOM mode or link mismatch: {name}")
        if stat.S_ISREG(mode) or stat.S_ISDIR(mode):
            require(not mode & (stat.S_ISUID | stat.S_ISGID), f"setuid or setgid payload member: {name}")
            require(not mode & stat.S_IWOTH, f"world-writable payload member: {name}")
            # The expanding account can read owner-only files. Installed as
            # root:wheel, every user must be able to traverse directories,
            # read runtime files and execute each bundle's declared binary.
            permissions = stat.S_IMODE(mode)
            if stat.S_ISDIR(mode):
                allowed = (0o755,)
            elif path.parent.name == "MacOS" and path.name in (NAME, PACE_BINARY.name):
                allowed = (0o555, 0o755)
            else:
                allowed = (0o444, 0o555, 0o644, 0o755)
            require(permissions in allowed, f"unsupported installed mode {permissions:04o}: {name}")
    require(not entries, f"incomplete BOM for {component.name}")


def check_pace_link(path, bundle, fmt):
    # The v1 PACE compatibility link is the only symlink in this installer.
    expected = "../../../" + str(PACE_SIGNATURE.relative_to("Contents"))
    require(fmt == "AAX" and path == bundle / PACE_LINK and path.is_symlink()
            and os.readlink(path) == expected,
            f"unexpected link or invalid PACE signature: {path}")
    for entry in (PACE_LINK, PACE_SIGNATURE):
        directory = bundle
        for name in entry.parts:
            require(not directory.is_symlink() and directory.is_dir(), "unexpected link in PACE signature path")
            # Looking up a differently cased name can succeed on macOS.
            require(name in os.listdir(directory), "missing exact PACE signature path")
            directory /= name
    target = bundle / PACE_SIGNATURE
    require(not target.is_symlink() and target.is_file() and target.stat().st_size > 0
            and target.stat().st_nlink == 1, "expected one regular, nonempty PACE signature")
    return expected


def check_pace_metadata(bundle, install_path, metadata, paths):
    link = bundle / PACE_LINK
    inner = bundle / PACE_BUNDLE
    if metadata is None and not os.path.lexists(inner) and not os.path.lexists(link):
        return
    check_pace_link(link, bundle, BUNDLES[install_path])
    plist = inner / "Contents/Info.plist"
    binary = bundle / PACE_BINARY
    envelope = inner / "Contents/_CodeSignature/CodeResources"
    files = {path for path in paths if (inner in path.parents or link.parents[1] in path.parents)
             and not path.is_dir()}
    require(files == {plist, binary, envelope, link, bundle / PACE_SIGNATURE}
            and all(path.stat().st_size > 0 for path in files), "unexpected or missing PACE bundle entries")
    info = read_info_plist(plist)
    require(info.get("CFBundlePackageType") == "BNDL", "PACE: missing or wrong package type")
    require(info["CFBundleIdentifier"] == PACE_ID
            and info["CFBundleExecutable"] == binary.name and binary.is_file() and os.access(binary, os.X_OK)
            and metadata is not None and metadata == {
                "path": str(install_path / PACE_BUNDLE), "id": PACE_ID,
                "CFBundleVersion": info["CFBundleVersion"],
                "CFBundleShortVersionString": info["CFBundleShortVersionString"]}
            and all(value.strip() for value in metadata.values()), "PACE bundle and Distribution metadata mismatch")


def check_resource_inventory(bundle, fmt, *, a2_enabled, pace_enabled):
    resources = bundle / "Contents/Resources"
    require(resources.is_dir() and not resources.is_symlink(),
            f"{fmt}: missing or invalid Resources directory")
    control_fmt = "AUv2" if fmt == "AU" else fmt
    allowed = set(RESOURCE_DISTRIBUTION_FILES)
    allowed.update({
        f"Tone3000Native.{control_fmt}.control-shipping.json",
        f"Tone3000Native.{control_fmt}.control-shipping-report.json",
    })
    if fmt != "AAX":
        allowed.add("AppIcon.icns")
    if a2_enabled:
        allowed.add("A2Calibration")
    if pace_enabled:
        allowed.add(PACE_LINK.parts[2])
    entries = list(resources.iterdir())
    require({entry.name for entry in entries} <= allowed,
            f"{fmt}: unexpected Resources inventory")
    for entry in entries:
        if entry.name == "ModelNotices":
            require(entry.is_dir() and not entry.is_symlink()
                    and {child.name for child in entry.iterdir()} == MODEL_NOTICE_FILES,
                    f"{fmt}: invalid ModelNotices inventory")
            for child in entry.iterdir():
                require(child.is_file() and not child.is_symlink() and child.stat().st_nlink == 1,
                        f"{fmt}: invalid ModelNotices file: {child.name}")
        elif entry.name in {"A2Calibration", PACE_LINK.parts[2]}:
            require(entry.is_dir() and not entry.is_symlink(),
                    f"{fmt}: invalid Resources directory: {entry.name}")
        else:
            require(entry.is_file() and not entry.is_symlink() and entry.stat().st_nlink == 1,
                    f"{fmt}: invalid Resources file: {entry.name}")


def check_package_info(component, receipt, path, pace, *, release_version=VERSION):
    package = parse_installer_xml(component / "PackageInfo")
    require(package.find(".//scripts") is None, f"{component.name}: unexpected install scripts")
    require(package.tag == "pkg-info" and package.attrib == {
        "identifier": receipt, "version": release_version, "install-location": "/", "auth": "root", "format-version": "2",
        "relocatable": "false", "postinstall-action": "none", "overwrite-permissions": "true",
        "generator-version": package.get("generator-version")}, f"{component.name}: PackageInfo component identity")
    fmt = BUNDLES[path]
    identifier = bundle_identifier(fmt)
    declaration = {"path": "./" + str(path), "id": identifier, "CFBundleVersion": release_version,
                   "CFBundleShortVersionString": release_version}
    expected = [declaration]
    if pace is not None:
        require(fmt == "AAX" and "path" in pace, "invalid PACE bundle path in Distribution metadata")
        expected.append(dict(pace, path="./" + pace["path"]))
    # pkgbuild upgrades these fixed paths. Only the app also requires strict identifier matching.
    ref = [("bundle", {"id": identifier}, 0)]
    directives = {"bundle-version": ref, "upgrade-bundle": ref, "update-bundle": [], "atomic-update-bundle": [],
                  "strict-identifier": ref if fmt == "Standalone" else [], "relocate": []}
    policy_start = 1 + len(expected)
    require([node.tag for node in package] == ["payload"] + ["bundle"] * len(expected) + list(directives)
            and not "".join(package.itertext()).strip() and not len(package[0])
            and [item.attrib for item in package[1:policy_start] if not len(item)] == expected
            and set(package[0].attrib) == {"numberOfFiles", "installKBytes"}
            and all(value.isdecimal() for value in package[0].attrib.values())
            and all(not node.attrib and [(item.tag, item.attrib, len(item)) for item in node] == directives[node.tag]
                    for node in package[policy_start:]),
            f"{component.name}: PackageInfo bundle mismatch")


def check_bom(component, payload, invoke, *, appledouble_hint=""):
    # Expansion silently consumes AppleDouble metadata. Inspect every component's BOM.
    members = invoke("lsbom", "-s", component / "Bom").splitlines()
    require(members, f"{component.name}: empty manifest")
    require(not any(re.search(r"(^|/)\._", path) for path in members),
            f"{component.name}: AppleDouble member{appledouble_hint}")
    require(payload.is_dir() and not payload.is_symlink(), f"missing payload in {component.name}")
    paths = list(payload.rglob("*"))
    require(sorted(Path(p) for p in members if p != ".") == sorted(p.relative_to(payload) for p in paths),
            f"{component.name}: manifest and payload differ")
    return paths


def expansion_identity(root):
    # Capture every component, ancestor and inspected file without following
    # links. Directory change times also record an entry replaced then restored.
    result = {}

    def capture(path):
        info = path.lstat()
        result[path] = (info.st_dev, info.st_ino, info.st_mode, info.st_nlink,
                        info.st_size, info.st_ctime_ns, info.st_mtime_ns)
        return stat.S_ISDIR(info.st_mode)

    require(capture(root.parent) and capture(root), "expanded payload changed or missing")
    directories = [root]
    while directories:
        directories.extend(path for path in directories.pop().iterdir() if capture(path))
    return result


def bundle_sha256(bundle):
    # Use the same fingerprint as the host recorder. Only package validation
    # needs the native tools directory, not the standalone SDK preflight.
    sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "native" / "tools"))
    try:
        from tone3000_bundle_hash import sha256
    finally:
        sys.path.pop(0)
    return sha256(bundle)


def require_retail_bundle_inventory(record):
    """Require the complete installer bundle fingerprint inventory for live use."""
    inventory = record.get("bundle_sha256_by_format")
    formats = set(BUNDLES.values())
    require(type(inventory) is dict and set(inventory) == formats,
            "retail installer receipt requires exactly one bundle SHA-256 pin per format")
    for fmt in formats:
        digest = inventory[fmt]
        require(type(digest) is str and HEX64.fullmatch(digest) and digest != "0" * 64,
                f"invalid {fmt} bundle SHA-256 pin")
    aax = record.get("pace_verified_aax_sha256")
    require(inventory["AAX"] == aax,
            "AAX bundle inventory pin differs from the PACE-verified installer payload")
    return inventory


def _strict_json_object(pairs):
    result = {}
    for key, value in pairs:
        require(key not in result, f"duplicate A2 calibration receipt key: {key}")
        result[key] = value
    return result


def _reject_json_constant(value):
    raise ValueError(f"non-finite A2 calibration receipt value: {value}")


def _pinned_a2_receipt_bytes(path):
    original = path.lstat()
    require(stat.S_ISREG(original.st_mode) and not stat.S_ISLNK(original.st_mode)
            and original.st_nlink == 1 and original.st_size <= A2_CALIBRATION_RECEIPT_MAX_BYTES,
            "A2 calibration receipt must be an absolute regular file")
    identity = (original.st_dev, original.st_ino, original.st_size,
                original.st_ctime_ns, original.st_mtime_ns)
    try:
        descriptor = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    except OSError as error:
        raise ValueError(f"cannot open A2 calibration receipt safely: {path}") from error
    with os.fdopen(descriptor, "rb") as source:
        opened = os.fstat(source.fileno())
        require((opened.st_dev, opened.st_ino, opened.st_size,
                 opened.st_ctime_ns, opened.st_mtime_ns) == identity,
                "A2 calibration receipt changed before read")
        data = source.read(A2_CALIBRATION_RECEIPT_MAX_BYTES + 1)
        require(len(data) <= A2_CALIBRATION_RECEIPT_MAX_BYTES,
                "A2 calibration receipt exceeds the maximum size")
        closed = os.fstat(source.fileno())
        require((closed.st_dev, closed.st_ino, closed.st_size,
                 closed.st_ctime_ns, closed.st_mtime_ns) == identity,
                "A2 calibration receipt changed during read")
    return data


def _a2_record_inventory(records, *, staged=False):
    require(isinstance(records, list) and records, "A2 calibration receipt requires records")
    inventory = {}
    for record in records:
        expected = {"filename", "sha256"}
        if staged:
            expected.add("size_bytes")
        require(isinstance(record, dict) and set(record) == expected,
                "invalid A2 calibration receipt record")
        filename, digest = record["filename"], record["sha256"]
        require(isinstance(filename, str) and filename and "/" not in filename
                and "\\" not in filename and filename not in (".", ".."),
                f"invalid A2 calibration record filename: {filename!r}")
        require(isinstance(digest, str) and HEX64.fullmatch(digest),
                f"invalid A2 calibration record digest: {filename!r}")
        key = filename.casefold()
        require(key not in inventory, f"duplicate A2 calibration record: {filename}")
        if staged:
            size = record["size_bytes"]
            require(type(size) is int and 0 < size <= 64 * 1024 * 1024,
                    f"invalid A2 calibration record size: {filename!r}")
            inventory[key] = (filename, digest, size)
        else:
            inventory[key] = (filename, digest)
    return inventory


def _read_a2_calibration_receipt(args, sdk_hash, vellum_hash):
    path = getattr(args, "a2_calibration_receipt", None)
    digest = getattr(args, "a2_calibration_receipt_sha256", None)
    provider_build = getattr(args, "a2_calibration_provider_build", None)
    require((path is None) == (digest is None),
            "A2 calibration receipt and SHA-256 must be supplied together")
    timing = timing_gate.approved_timing(args, path is not None)
    if path is None:
        require(provider_build is None, "A2 calibration provider build requires a receipt pin")
        return None
    require(provider_build is not None and isinstance(provider_build, str) and provider_build,
            "A2 calibration receipt requires an independent provider-build pin")
    path = Path(path)
    require(path.is_absolute() and path.is_file() and not path.is_symlink(),
            "A2 calibration receipt must be an absolute regular file")
    require(isinstance(digest, str) and HEX64.fullmatch(digest),
            "expected lowercase A2 calibration receipt SHA-256")
    data = _pinned_a2_receipt_bytes(path)
    actual = hashlib.sha256(data).hexdigest()
    require(actual == digest, f"A2 calibration receipt SHA-256 mismatch: expected {digest}, got {actual}")
    receipt = json.loads(data.decode("utf-8"), object_pairs_hook=_strict_json_object,
                         parse_constant=_reject_json_constant)
    keys = {"schema", "sdk_version", "provider_build", "manifest_name", "manifest_sha256",
            "source_commit", "pulp_commit", "vellum_version", "sdk_archive_sha256",
            "vellum_archive_sha256", "interpretation", "records", "formats",
            "timing_manifest_sha256", "dawn_revision"}
    require(isinstance(receipt, dict) and set(receipt) == keys,
            "invalid A2 calibration staging receipt schema")
    require(receipt["schema"] == A2_CALIBRATION_RECEIPT_SCHEMA
            and receipt["interpretation"] == A2_CALIBRATION_INTERPRETATION,
            "invalid A2 calibration staging receipt schema")
    require(receipt["sdk_version"] == args.sdk and receipt["source_commit"] == args.source
            and receipt["pulp_commit"] == args.pulp and receipt["vellum_version"] == args.vellum_version
            and receipt["provider_build"] == provider_build
            and receipt["sdk_archive_sha256"] == sdk_hash
            and receipt["vellum_archive_sha256"] == vellum_hash,
            "A2 calibration receipt provenance does not match the verified release inputs")
    require(isinstance(receipt["manifest_name"], str) and receipt["manifest_name"]
            and Path(receipt["manifest_name"]).name == receipt["manifest_name"],
            "invalid A2 calibration manifest name")
    require(isinstance(receipt["manifest_sha256"], str) and HEX64.fullmatch(receipt["manifest_sha256"]),
            "invalid A2 calibration manifest SHA-256")
    require(receipt["timing_manifest_sha256"] == args.a2_timing_manifest_sha256 and
            isinstance(receipt["dawn_revision"], str) and re.fullmatch("[a-f0-9]{40}", receipt["dawn_revision"]),
            "A2 timing provenance mismatch")
    top = _a2_record_inventory(receipt["records"])
    from stage_a2_calibration import require_release_pair
    require_release_pair(expected_release_version(args), [name for name, _ in top.values()])
    require(isinstance(receipt["formats"], list) and len(receipt["formats"]) == len(BUNDLES),
            "A2 calibration receipt must contain exactly five formats")
    by_format = {}
    for entry in receipt["formats"]:
        require(isinstance(entry, dict) and set(entry) == {"format", "resource_path", "records"},
                "invalid A2 calibration format receipt")
        fmt, resource_path = entry["format"], entry["resource_path"]
        require(fmt in set(BUNDLES.values()) and fmt not in by_format,
                "duplicate or unexpected A2 calibration format")
        require(isinstance(resource_path, str) and not Path(resource_path).is_absolute()
                and "\\" not in resource_path and "//" not in resource_path
                and all(part not in ("", ".", "..") for part in Path(resource_path).parts),
                "invalid A2 calibration resource path")
        inventory = _a2_record_inventory(entry["records"], staged=True)
        require(set(inventory) == set(top), f"{fmt}: A2 calibration record set differs from receipt")
        require(all(inventory[key][1] == top[key][1] for key in inventory),
                f"{fmt}: A2 calibration record hashes differ from receipt")
        # The size field is format-local evidence. It is checked against bytes below.
        by_format[fmt] = (resource_path, inventory)
    require(set(by_format) == set(BUNDLES.values()), "A2 calibration receipt format set mismatch")
    return {"path": path, "sha256": actual, "formats": by_format, "records": top,
            "approved": receipt, "timing": timing}


def check_uncalibrated_executable(binary, *, preview_manifest_sha256=None):
    with timing_gate.open_directory(binary.parent) as directory, \
            timing_gate.open_file(directory, binary.name) as (source, info):
        require(info.st_nlink == 1 and info.st_size > 0, "invalid A2 product executable")
        timing_gate.executable_identity(source, None)
        if preview_manifest_sha256 is not None:
            preview_records.check_identity(source, preview_manifest_sha256)


def _check_a2_calibration_evidence(receipt, found):
    present = {}
    for path, fmt in BUNDLES.items():
        bundle, _ = found[path]
        resources = bundle / "Contents/Resources/A2Calibration"
        if os.path.lexists(resources):
            present[fmt] = resources
    if receipt is None:
        require(not present, "A2Calibration resources require a pinned staging receipt; uncalibrated rehearsal cannot prove release")
        for path in BUNDLES:
            bundle, _ = found[path]
            check_uncalibrated_executable(bundle / "Contents/MacOS" / NAME)
        return
    for path, fmt in BUNDLES.items():
        bundle, _ = found[path]
        resources = bundle / "Contents/Resources/A2Calibration"
        require(fmt in present and resources.is_dir() and not resources.is_symlink(),
                f"{fmt}: missing or invalid A2Calibration resources")
        expected_path, inventory = receipt["formats"][fmt]
        require(expected_path == str(path / "Contents/Resources/A2Calibration"),
                f"{fmt}: A2 calibration resource path mismatch")
        names = os.listdir(resources)
        require(sorted(names) == sorted(entry[0] for entry in inventory.values()),
                f"{fmt}: A2 calibration resource inventory mismatch")
        records = {}
        for key, (filename, digest, size) in inventory.items():
            target = resources / filename
            require(target.is_file() and not target.is_symlink() and target.stat().st_nlink == 1,
                    f"{fmt}: invalid A2 calibration record: {filename}")
            data = target.read_bytes()
            require(len(data) == size and hashlib.sha256(data).hexdigest() == digest,
                    f"{fmt}: A2 calibration record hash mismatch: {filename}")
            records[filename] = data
        approval = receipt["approved"]
        pins = {name: digest for name, digest in receipt["records"].values()}
        info = json.loads((bundle / "Contents/Resources/pulp-build-info.json").read_bytes(),
                          object_pairs_hook=unique_fields)
        require(info["runtime_pins"]["dawn"]["commit"] == approval["dawn_revision"],
                f"{fmt}: A2 timing Dawn revision mismatch")
        timing_gate.verify_linked_table(
            bundle / "Contents/MacOS" / NAME, receipt["timing"], approval["manifest_sha256"],
            approval["sdk_version"], approval["provider_build"], pins, records,
            approval["pulp_commit"], approval["dawn_revision"])
    # All five payloads matched the same pins. Reuse the last verified bytes.
    return timing_gate.release_pair(receipt["timing"], records)


def check_payloads(root, args, sdk_hash, vellum_hash, provider, *, a2_receipt=None, preview_pins=None,
                   release_version=VERSION):
    expected = expansion_identity(root)

    def unchanged():
        require(expansion_identity(root) == expected, "expanded payload changed during validation")

    def inspect(*command):
        unchanged()
        result = run(*command)
        unchanged()
        return result

    components = check_distribution(root, release_version=release_version)
    require({entry.name for entry in root.iterdir()} == {"Distribution", *components},
            "unexpected top-level component set")
    found = {}
    for component in root.glob("*.pkg"):
        receipt, expected_bundle, pace = components[component.name]
        require(component.is_dir() and not component.is_symlink(),
                f"{component.name}: invalid component directory")
        require({item.name for item in component.iterdir()} == {"Bom", "PackageInfo", "Payload"}
                and all(item.is_file() and not item.is_symlink()
                        for item in (component / "Bom", component / "PackageInfo")),
                f"{component.name}: unexpected component files")
        payload = component / "Payload"
        check_package_info(component, receipt, expected_bundle, pace, release_version=release_version)
        paths = check_bom(component, payload, inspect)
        check_bom_types(component, payload, paths, inspect)
        allowed_pace = {expected_bundle / entry for entry in PACE_ENTRIES} if pace is not None else set()
        for path in paths:
            relative = path.relative_to(payload)
            if path.name.casefold() in PACE_NAMES:
                require(relative in allowed_pace, f"unexpected link or undeclared PACE member: {relative}")
            if path.is_symlink():
                check_pace_link(path, payload / expected_bundle, BUNDLES[expected_bundle])
                continue
            require(not path.name.startswith("._"), f"unexpected AppleDouble member: {relative}")
            if relative in BUNDLES:
                require(relative == expected_bundle, f"wrong component for {relative}")
                require(path.is_dir() and relative not in found, f"duplicate or invalid {relative}")
                found[relative] = (path, pace is not None)
            elif expected_bundle not in relative.parents:
                # Only the directories needed to reach this component's own bundle may sit outside it.
                require(path.is_dir() and relative in expected_bundle.parents,
                        f"extra path or wrong component: {relative}")
            elif path.is_dir():
                # This AAX directory is intentionally created by the native preview target.
                require(any(path.iterdir()) or (BUNDLES[expected_bundle] == "AAX"
                        and relative == expected_bundle / "Contents/Factory Presets"),
                        f"unexpected empty directory: {relative}")
            else:
                require(path.is_file() and path.stat().st_nlink == 1,
                        f"unsupported payload member or hardlink: {relative}")
                marker = FORBIDDEN.search(path.read_bytes())
                if marker:
                    raise ValueError(f"forbidden marker {marker[0].decode()} in {relative}")
        if BUNDLES[expected_bundle] == "AAX":
            check_pace_metadata(payload / expected_bundle, expected_bundle, pace, paths)
    missing = [fmt for path, fmt in BUNDLES.items() if path not in found]
    require(not missing, f"missing formats: {missing}")
    bundle_inventory = {}
    verified_aax = None
    for path, fmt in BUNDLES.items():
        bundle, wrapped = found[path]
        check_bundle(bundle, fmt, args, sdk_hash, vellum_hash, provider, inspect, wrapped=wrapped,
                     release_version=release_version)
        check_resource_inventory(bundle, fmt, a2_enabled=a2_receipt is not None or preview_pins is not None,
                                 pace_enabled=wrapped)
        # Hash the actual verified expanded bundle with the same shared
        # fingerprint used by the live verifier. AAX includes its PACE tree.
        bundle_inventory[fmt] = bundle_sha256(bundle)
        if fmt == "AAX" and wrapped:
            # The signed PACE subtree has passed sign-only verification above.
            verified_aax = bundle_inventory[fmt]
        print(f"PASS: {fmt} payload, provenance and Apple signature", file=sys.stderr)
    if preview_pins is not None:
        for bundle, _ in found.values():
            preview_records.check_files(bundle / "Contents/Resources", preview_pins)
            check_uncalibrated_executable(bundle / "Contents/MacOS" / NAME,
                                          preview_manifest_sha256=args.preview_manifest_sha256)
        release_pair = None
    else:
        release_pair = _check_a2_calibration_evidence(a2_receipt, found)
    unchanged()
    require(set(bundle_inventory) == set(BUNDLES.values()), "incomplete verified bundle SHA-256 inventory")
    return bundle_inventory, verified_aax, release_pair


class ReleaseSDK(NamedTuple):
    sdk: str
    pulp: str
    sdk_archive_sha256: str
    vellum_version: str
    vellum_archive_sha256: str


# Official build inputs for the shipped v0.0.4 installer.
APPROVED_SDK = ReleaseSDK(
    "1.321.0", "235132f6f963a7aed8a2f1f8505a7eb780dca90f",
    "6a31b32f0846da7576731eba28e23fc060f18947820a7c9f9c9bc90d0f457624",
    "0.2.13", "9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98",
)
# These pins cover the SDK inputs only. Both A2 tiers still need measured
# worker timing, calibration and live receipts on the release artifacts.
APPROVED_SDK_V005 = ReleaseSDK(
    "1.333.0", "ea830d94af0ac49c5d88d86804153b318785a8be",
    "0727fa699459c67834e62dc4644e01f1c6a196af6c943f77989f1987258dedb2",
    "0.2.16", "446ed864392c89651d533dcb76edd68bfee3b1ae9480d417003b9f45104de242",
)

# Historical v0.0.4 policy. Successors have their own execution requirements.
A2_ON_CPU = True

# Retain only independently checked historical combinations for inspection.
# The SDK verifier runs the matching tagged source's provenance script.
DIAGNOSTIC_SDKS = frozenset({
    ReleaseSDK("1.319.0", "e3d16c0cebd363d1f00bffdcb79ac0c023924c36",
               "345f6f49787806f93ee887b339220e9322266afdf10b85db0eda626fcca10fac",
               "0.2.13", "9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98"),
    ReleaseSDK("1.320.0", "b8de4643622ad3793816bb6632b8b08e51c69f89",
               "fed648cea434423c072c1001e3a9b9f7bb7e38090e9ddc46fe4007a3ad9ec9a5",
               "0.2.13", "9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98"),
})


def expected_release_version(args):
    release_version = getattr(args, "release_version", VERSION)
    require(release_version in RELEASE_VERSIONS, "unsupported installer release version")
    return release_version


def a2_on_cpu_for_version(version):
    require(version in RELEASE_VERSIONS, "unsupported installer release version")
    return version == "0.0.4" and A2_ON_CPU


def approved_sdk_for_version(release_version):
    require(release_version in RELEASE_VERSIONS, "unsupported installer release version")
    approved = {"0.0.4": APPROVED_SDK, "0.0.5": APPROVED_SDK_V005}[release_version]
    require(approved is not None and approved not in DIAGNOSTIC_SDKS
            and approved.sdk not in HELD_SDK_VERSIONS
            and approved.sdk_archive_sha256 not in HELD_SDK_ARCHIVE_SHA256,
            f"expected an approved SDK pin for installer {release_version} from an independently verified official release")
    return approved


def verify_archive_pins(args, *, release=True):
    release_version = expected_release_version(args)
    require(re.fullmatch("[0-9a-f]{40}", args.source) and re.fullmatch("[0-9a-f]{40}", args.pulp),
            "expected full source and Pulp commit IDs")
    require(RELEASE_VERSION.fullmatch(args.sdk), "invalid or held Pulp SDK version")
    supplied = ReleaseSDK(args.sdk, args.pulp, args.sdk_archive_sha256,
                          args.vellum_version, args.vellum_archive_sha256)
    if not release and release_version == "0.0.4" and supplied in DIAGNOSTIC_SDKS:
        return
    require(args.sdk not in HELD_SDK_VERSIONS, "held Pulp SDK version")
    require(RELEASE_VERSION.fullmatch(args.vellum_version)
            and tuple(map(int, args.vellum_version.split("."))) >= (0, 2, 13),
            "invalid or held Vellum version")
    require(HEX64.fullmatch(args.sdk_archive_sha256) and HEX64.fullmatch(args.vellum_archive_sha256),
            "expected lowercase SHA-256 SDK and Vellum archive digests")
    require(args.sdk_archive_sha256 not in HELD_SDK_ARCHIVE_SHA256, "held Pulp SDK archive")
    require(supplied == approved_sdk_for_version(release_version),
            f"expected an approved SDK pin for installer {release_version} from an independently verified official release")


def verify_archives(args, sdk_snapshot=None, *, release=True):
    verify_archive_pins(args, release=release)
    with (tempfile.TemporaryFile() if sdk_snapshot is None else nullcontext(sdk_snapshot)) as snapshot:
        require(snapshot.seek(0, os.SEEK_END) == 0, "expected an empty Pulp SDK snapshot")
        sdk_hash = verified_archive_sha256("Pulp SDK", args.sdk_archive, args.sdk_archive_sha256, snapshot)
        check_sdk_libraries(snapshot)
    with tempfile.TemporaryFile() as snapshot:
        vellum_hash = verified_archive_sha256("Vellum SDK", args.vellum_archive, args.vellum_archive_sha256, snapshot)
        provider = archive_provider(snapshot)
    return sdk_hash, vellum_hash, provider


def package_identity(info):
    require(stat.S_ISREG(info.st_mode) and info.st_size > 0, "expected a nonempty regular package")
    require(not info.st_mode & (stat.S_ISUID | stat.S_ISGID), "privileged package mode")
    return info.st_dev, info.st_ino, info.st_size, info.st_ctime_ns, info.st_mtime_ns


def stream_sha256(stream):
    digest = hashlib.sha256()
    for chunk in iter(lambda: stream.read(1024 * 1024), b""):
        digest.update(chunk)
    return digest.hexdigest()


def package_sha256(package):
    with package.open("rb") as source:
        return stream_sha256(source)


def snapshot_package(package, snapshot, expected):
    require(HEX64.fullmatch(expected), "expected lowercase package SHA-256")
    original = package_identity(package.lstat())
    # Refuse a symlink or a special file even if the path changes after lstat.
    with os.fdopen(os.open(package, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK), "rb") as source:
        require(package_identity(os.fstat(source.fileno())) == original, "package changed before copy")
        with snapshot.open("x+b") as output:
            shutil.copyfileobj(source, output, length=1024 * 1024)
            output.flush()
            os.fchmod(output.fileno(), 0o400)
            frozen = package_identity(os.fstat(output.fileno()))
            output.seek(0)
            actual = stream_sha256(output)
        require(package_identity(os.fstat(source.fileno())) == original, "package changed during copy")
    require(actual == expected and frozen[2] == original[2],
            f"package SHA-256 mismatch: expected {expected}, got {actual}")
    return original, actual, frozen


# Never let TMPDIR, a symlink or an untrusted intermediate directory choose
# where pathname-based installer tools reopen the verified bytes.
SNAPSHOT_ROOT = Path("/private/tmp" if sys.platform == "darwin" else "/tmp")


def snapshot_root_identity():
    require(SNAPSHOT_ROOT.is_absolute(), "expected an absolute snapshot root")
    chain = []
    for path in (*reversed(SNAPSHOT_ROOT.parents), SNAPSHOT_ROOT):
        info = path.lstat()
        require(stat.S_ISDIR(info.st_mode) and info.st_uid == 0
                and (not (info.st_mode & 0o022) or (path == SNAPSHOT_ROOT and info.st_mode & stat.S_ISVTX)),
                f"untrusted snapshot root: {path}")
        chain.append((info.st_dev, info.st_ino, info.st_mode))
    return chain


def private_directory_identity(path):
    info = path.lstat()
    require(path.parent == SNAPSHOT_ROOT and stat.S_ISDIR(info.st_mode) and info.st_uid == os.geteuid()
            and stat.S_IMODE(info.st_mode) == 0o700, "untrusted snapshot directory")
    # A directory rename followed by restoration can preserve every leaf
    # identity. The private directory's change time also covers that case.
    return info.st_dev, info.st_ino, info.st_ctime_ns


def require_retail_aax(record):
    digest = record.get("pace_verified_aax_sha256")
    require(record.get("schema") == INSTALLER_SCHEMA and isinstance(digest, str)
            and HEX64.fullmatch(digest) and digest != "0" * 64
            and record.get("pace_verified") is True and record.get("copy_protected") is False,
            "retail Pro Tools requires a PACE-signed AAX bundle verified in this installer. "
            "Fusion copy protection is unnecessary. Use --inspect-only for internal checks.")


class ReleaseChoice(argparse.Action):
    def __call__(self, parser, namespace, values, option_string=None):
        if getattr(namespace, self.dest) is not None:
            parser.error(f"duplicate {option_string}")
        setattr(namespace, self.dest, values)


def preview_requested(args):
    # Version and absent inputs never opt a release into preview.
    policy = getattr(args, "release_class", "strict")
    require(policy in ("strict", "preview"), "unknown release class")
    if policy == "strict":
        return False
    require(expected_release_version(args) == "0.0.5", "preview is only available for 0.0.5")
    return True


def validate(args, *, inspect_only=False):
    release_version = expected_release_version(args)
    preview = preview_requested(args)
    require(not (preview and inspect_only), "preview requires full installer verification")
    require(re.fullmatch("[A-Z0-9]{10}", args.team), "invalid Developer ID team")
    sdk_hash, vellum_hash, (name, image) = verify_archives(args, release=not inspect_only)
    provider = name, provider_digest(image)
    a2_receipt = _read_a2_calibration_receipt(args, sdk_hash, vellum_hash)
    require(not preview or a2_receipt is None, "preview cannot carry calibrated evidence")
    preview_pins = preview_records.manifest(args, preview)
    ancestors = snapshot_root_identity()
    prefix = f"tone3000-v{release_version.replace('.', '')}-"
    with tempfile.TemporaryDirectory(prefix=prefix, dir=SNAPSHOT_ROOT) as directory:
        pkg = Path(directory) / "installer.pkg"
        # Isolate extraction writes one level below the pinned directory so
        # its change time stays stable for the entire validation.
        root = pkg.parent / "payload" / "expanded"
        root.parent.mkdir(mode=0o700)
        created = private_directory_identity(pkg.parent)
        original, digest, snapshot = snapshot_package(args.package, pkg, args.package_sha256)
        private = private_directory_identity(pkg.parent)
        require(created[:2] == private[:2], "package snapshot changed during copy")

        def assert_pinned():
            require(snapshot_root_identity() == ancestors and private_directory_identity(pkg.parent) == private
                    and package_identity(pkg.lstat()) == snapshot, "package snapshot changed during validation")

        def installer(*command):
            assert_pinned()
            result = run(*command)
            assert_pinned()
            return result

        signature = installer("pkgutil", "--check-signature", pkg)
        require(re.search(rf"(?m)^\s*1\. Developer ID Installer: [^\n]+ \({args.team}\)$", signature),
                "unexpected installer signing identity")
        installer("xcrun", "stapler", "validate", pkg)
        installer("spctl", "--assess", "--type", "install", pkg)
        installer("pkgutil", "--expand-full", pkg, root)
        bundle_inventory, verified_aax, release_pair = check_payloads(
            root, args, sdk_hash, vellum_hash, provider, a2_receipt=a2_receipt,
            preview_pins=preview_pins, release_version=release_version)
        assert_pinned()
        require(package_sha256(pkg) == digest, "package snapshot changed during validation")
        assert_pinned()
        require(package_identity(args.package.lstat()) == original, "package changed during validation")
    if inspect_only:
        print("Internal inspection only. No release receipt issued.", file=sys.stderr)
        return None
    receipt = {"schema": INSTALLER_SCHEMA, "version": release_version, "source": args.source,
               "package_size": snapshot[2], "package_sha256": digest, "pulp": args.pulp, "sdk": args.sdk,
               "sdk_archive_sha256": sdk_hash, "vellum_version": args.vellum_version,
               "vellum_archive_sha256": vellum_hash, "team": args.team,
               "pace_verified_aax_sha256": verified_aax,
               "pace_verified": verified_aax is not None, "copy_protected": False,
               "bundle_sha256_by_format": bundle_inventory}
    require_retail_aax(receipt)
    require_retail_bundle_inventory(receipt)
    if preview:
        require(release_pair is None, "preview cannot claim a measured pair")
        receipt["release_class"] = "preview"
        receipt["preview_manifest_sha256"] = args.preview_manifest_sha256
        receipt["preview_records"] = preview_pins
        return receipt
    if a2_on_cpu_for_version(release_version):
        # check_payloads already refused calibration records and timing tables in all five products.
        require(a2_receipt is None, "v0.0.4 runs A2 on the CPU. Build and validate it without A2 calibration or timing.")
        receipt["a2_execution"] = "cpu"
        return receipt
    # Allow uncalibrated inspections and preserve package and PACE diagnostics.
    require(a2_receipt is not None,
            "Release requires a pinned A2 calibration staging receipt and timing manifest. "
            "Use --inspect-only for uncalibrated rehearsals.")
    verified_names = {name for name, _ in a2_receipt["records"].values()}
    require(isinstance(release_pair, list) and len(release_pair) == 2
            and all(isinstance(name, str) and name in verified_names for name in release_pair)
            and release_pair == timing_gate.supported_pair(release_pair),
            "Release requires a supported A2 Lite/Full pair on one hardware model and macOS build "
            "with 12 passing cells and 9 measured worker shapes per tier. Use --inspect-only for diagnostics.")
    receipt["a2_release_pair"] = release_pair
    receipt["a2_calibration_receipt_sha256"] = a2_receipt["sha256"]
    receipt["a2_timing_manifest_sha256"] = a2_receipt["approved"]["timing_manifest_sha256"]
    return receipt


def add_provenance_arguments(parser):
    parser.add_argument("--source", required=True, help="expected TONE3000 commit")
    parser.add_argument("--sdk", required=True, help="approved Pulp SDK version")
    parser.add_argument("--sdk-archive", required=True, type=Path, help="Pulp SDK archive file used for the build")
    parser.add_argument("--sdk-archive-sha256", required=True,
                        help="approved Pulp SDK archive SHA-256")
    parser.add_argument("--vellum-version", required=True, help="approved Vellum SDK version")
    parser.add_argument("--vellum-archive", required=True, type=Path, help="Vellum archive file pinned by Pulp")
    parser.add_argument("--vellum-archive-sha256", required=True,
                        help="approved Vellum SDK archive SHA-256")
    parser.add_argument("--pulp", required=True, help="expected Pulp commit")


def add_calibration_arguments(parser):
    timing_gate.add_arguments(parser)
    parser.add_argument("--a2-calibration-receipt", type=Path,
                        help="staging receipt binding the extracted A2 calibration resources")
    parser.add_argument("--a2-calibration-receipt-sha256",
                        help="independently pinned SHA-256 of the A2 calibration staging receipt")
    parser.add_argument("--a2-calibration-provider-build",
                        help="provider build ID recorded in the A2 calibration staging receipt")


def add_preview_arguments(parser):
    parser.add_argument("--release-class", choices=("strict", "preview"), action=ReleaseChoice,
                        help="strict by default. Preview still requires a signed, stapled retail package")
    parser.add_argument("--preview-manifest", type=Path, action=ReleaseChoice)
    parser.add_argument("--preview-manifest-sha256", action=ReleaseChoice)


def release_args(parser, argv):
    args = parser.parse_args(argv)
    args.release_class = args.release_class or "strict"
    versions = args.release_version or [VERSION]
    if args.release_class == "preview" and len(versions) != 1:
        parser.error("duplicate --release-version")
    # Preserve argparse's original last-value semantics for strict releases.
    args.release_version = versions[-1]
    return args


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("package", type=Path)
    add_preview_arguments(parser)
    parser.add_argument("--release-version", choices=RELEASE_VERSIONS, action="append",
                        help="installer release version to validate")
    parser.add_argument("--package-sha256", required=True, help="pinned post-staple installer SHA-256")
    add_provenance_arguments(parser)
    add_calibration_arguments(parser)
    parser.add_argument("--team", required=True, help="expected Apple Developer ID team")
    parser.add_argument("--inspect-only", action="store_true",
                        help="inspect an internal package, including Apple-only AAX, without a release receipt")
    try:
        args = release_args(parser, argv)
        receipt = validate(args, inspect_only=args.inspect_only)
    except (OSError, ValueError, KeyError, TypeError, plistlib.InvalidFileException,
            ET.ParseError, tarfile.TarError, EOFError, subprocess.CalledProcessError) as error:
        sys.exit(f"FAIL: {error}")
    if receipt is not None:
        print(json.dumps(receipt, sort_keys=True))


if __name__ == "__main__":
    main()
