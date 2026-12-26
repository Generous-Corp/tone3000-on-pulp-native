"""Read-only macOS installer checks for the signed, stapled TONE3000 v0.0.4."""
import argparse
import hashlib
import json
import os
import plistlib
import re
import struct
import subprocess
import sys
import tarfile
import tempfile
from urllib.parse import unquote
import xml.etree.ElementTree as ET
from pathlib import Path

NAME = "TONE3000 Native Preview"
BUNDLE_ID = "com.generouscorp.tone3000.preview"
VERSION = "0.0.4"
HEX64 = re.compile(r"[0-9a-f]{64}")
RELEASE_VERSION = re.compile(r"(?:0|[1-9][0-9]*)(?:\.(?:0|[1-9][0-9]*)){2}")
# Pulp v1.312.0 still pins the Vellum v0.2.12 provider from the shipping regression.
HELD_SDK_VERSIONS = {"1.309.0", "1.310.0", "1.311.0", "1.312.0"}
BUNDLES = {
    Path(f"Applications/{NAME}.app"): "Standalone",
    Path(f"Library/Audio/Plug-Ins/Components/{NAME}.component"): "AU",
    Path(f"Library/Audio/Plug-Ins/VST3/{NAME}.vst3"): "VST3",
    Path(f"Library/Audio/Plug-Ins/CLAP/{NAME}.clap"): "CLAP",
    Path(f"Library/Application Support/Avid/Audio/Plug-Ins/{NAME}.aaxplugin"): "AAX",
}
# Byte checks for Pulp tracing-off, reload-ship, bridge-exec-off and dev-env-off.
# Keep the separate Pulp scanner for demangled symbols and linked dependencies.
FORBIDDEN = re.compile(
    rb"PULP_TRACING_COMPILED_IN__DO_NOT_SHIP|PULP_RELOAD_DEV_WATCHER_ACTIVE|"
    rb"register_platform_services_exec_api|execAsync|PULP_DEV_HOT_RELOAD|PULP_RELOAD_LOGIC_PATH|"
    rb"resolve_logic_path|PULP_SKP_CAPTURE_DIR|PULP_TEST_POINTER_DRAG|PULP_PARTIAL_RENDERING_DEBUG|"
    rb"PULP_PARTIAL_REPAINT|PULP_TEST_FORCE_WIN_FRAME_TIMER_FAILURE|PULP_EMBED_GPU_FRAME_STAT|"
    rb"FORGE_MODULAR_TEST_PROMPT|SC_GPU"
)
WRAPTOOL = "/Applications/PACEAntiPiracy/Eden/Fusion/bin/wraptool"
PROVIDER = "libvellum-skia-dawn-provider-*.dylib"


def run(*command):
    return subprocess.check_output(command, text=True)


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
    print(f"PASS: {name} archive SHA-256 {actual}  {path}")
    return actual


def bundle_identifier(fmt):
    return BUNDLE_ID if fmt == "Standalone" else f"{BUNDLE_ID}.{fmt.lower()}"


def provider_digest(data):
    """Hash the arm64 provider bytes that Apple signing must preserve."""
    error = "invalid arm64 Vellum provider layout"
    require(len(data) >= 32, error)
    magic, cpu, subtype, kind, count, size = struct.unpack_from("<6I", data)
    require((magic, cpu, subtype, kind) == (0xfeedfacf, 0x0100000c, 0, 6), error)  # arm64 MH_DYLIB
    pos, end = 32, 32 + size
    require(end <= len(data), error)
    linkedit = signature = None
    for _ in range(count):
        require(pos + 8 <= end, error)
        cmd, length = struct.unpack_from("<2I", data, pos)
        require(length >= 8 and pos + length <= end, error)
        if cmd == 0x19 and data[pos + 8:pos + 24] == b"__LINKEDIT".ljust(16, b"\0"):
            require(linkedit is None and length == 72, error)  # LC_SEGMENT_64, no sections
            linkedit = pos
        elif cmd == 0x1d:  # LC_CODE_SIGNATURE
            require(signature is None and length == 16, error)
            signature = pos
        pos += length
    require(pos == end and linkedit is not None and signature is not None and linkedit < signature, error)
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


def archive_provider(snapshot):
    snapshot.seek(0)
    result = None
    with tarfile.open(fileobj=snapshot, mode="r|gz") as archive:
        for member in archive:
            path = Path(member.name)
            if path.parent == Path("sdk/lib") and path.match(PROVIDER):
                require(result is None and member.isfile(), "expected one Vellum provider in SDK")
                with archive.extractfile(member) as source:
                    result = path.name, provider_digest(source.read())
    require(result is not None, "missing Vellum provider in SDK")
    return result


def check_bundle(bundle, fmt, args, sdk_hash, vellum_hash, provider):
    contents = bundle / "Contents"
    info = plistlib.loads((contents / "Info.plist").read_bytes())
    binary = contents / "MacOS" / NAME
    require(info["CFBundleIdentifier"] == bundle_identifier(fmt)
            and info["CFBundleVersion"] == info["CFBundleShortVersionString"] == VERSION
            and info["CFBundleExecutable"] == NAME and binary.is_file()
            and os.access(binary, os.X_OK) and binary.stat().st_size > 0,
            f"{fmt}: wrong bundle identity, version or executable")

    record = json.loads((contents / "Resources/pulp-build-info.json").read_bytes(),
                        object_pairs_hook=unique_fields)
    product, sdk, pins = record["product"], record["pulp_sdk"], record["runtime_pins"]["pulp"]
    require(record["schema"] == "pulp.build-info.v1" and product["name"] == NAME
            and product["bundle_id"] == BUNDLE_ID and product["format"] == fmt
            and product["version"] == VERSION and product["source_git_sha"] == args.source
            and product["source_git_dirty"] is False and record["build"]["type"] == "Release",
            f"{fmt}: dirty or mismatched product provenance")
    require(sdk["provenance_kind"] == "release" and pins["source_git_dirty"] is False
            and pins["build_type"] == "Release" and sdk["version"] == pins["sdk_version"] == args.sdk
            and sdk["source_git_sha"] == pins["source_git_sha"] == args.pulp
            and sdk["archive_sha256"] == sdk_hash
            and sdk["vellum_version"] == args.vellum_version
            and sdk["vellum_archive_sha256"] == vellum_hash,
            f"{fmt}: dirty or mismatched SDK/Vellum provenance")

    name, digest = provider
    library = contents / "MacOS" / name
    component = "Vellum::SkiaDawnProvider"
    declared = [(lib["component"], lib["file"]) for lib in record.get("bundled_runtime_libraries", [])
                if lib["component"] == component or Path(lib["file"]).match(PROVIDER)]
    require(declared == [(component, name)] and list(bundle.rglob(PROVIDER)) == [library] and library.is_file(),
            f"{fmt}: expected exactly one declared Vellum provider matching the SDK")
    require(provider_digest(library.read_bytes()) == digest, f"{fmt}: Vellum provider differs from SDK")

    requirement = (f'anchor apple generic and certificate leaf[subject.OU] = "{args.team}" '
                   'and certificate leaf[field.1.2.840.113635.100.6.1.13] exists')
    run("codesign", "--verify", "--strict", "--verbose=2", "-R=" + requirement, library)
    run("codesign", "--verify", "--deep", "--strict", "--verbose=2", "-R=" + requirement, bundle)
    if fmt == "AAX":
        run(WRAPTOOL, "verify", "--in", bundle)
    if fmt == "Standalone":
        run("spctl", "--assess", "--type", "execute", bundle)


def installer_components():
    # Pulp's single-product installer assigns one flat choice and receipt per format.
    components = {}
    for path, fmt in BUNDLES.items():
        suffix = "app" if fmt == "Standalone" else fmt.lower()
        choice = "tone3000-native-preview" if fmt == "Standalone" else f"plugin-0-{suffix}"
        components[choice] = (f"com.pulp.TONE3000.{choice}.pkg", f"{NAME}.{suffix}.pkg", path)
    return components


def check_distribution(root):
    distribution = root / "Distribution"
    require(distribution.is_file() and not distribution.is_symlink(), "missing outer Distribution manifest")
    document = ET.parse(distribution).getroot()
    require(document.tag == "installer-gui-script"
            and document.findtext("title") == f"TONE3000 {VERSION}",
            "unexpected outer Distribution title or root")
    components = installer_components()
    outlines = document.findall("choices-outline")
    require(len(outlines) == 1 and all(line.tag == "line" and not len(line) for line in outlines[0])
            and sorted(line.get("choice", "") for line in outlines[0]) == sorted(components),
            "outer Distribution choices outline mismatch")
    choices = document.findall("choice")
    require(sorted(choice.get("id", "") for choice in choices) == sorted(components),
            "outer Distribution choice set mismatch")
    for choice in choices:
        receipt, _, _ = components[choice.get("id")]
        require(choice.get("selected", "true") == choice.get("start_selected", "true") == "true"
                and len(choice) == 1 and choice[0].tag == "pkg-ref"
                and choice[0].attrib == {"id": receipt} and not len(choice[0])
                and not (choice[0].text or "").strip(), "outer Distribution choice reference mismatch")

    packages = {receipt: (filename, path) for receipt, filename, path in components.values()}
    declarations = document.findall("pkg-ref")
    require(len(document.findall(".//pkg-ref")) == len(declarations) + len(choices),
            "unexpected nested Distribution reference")
    seen, metadata = set(), set()
    for ref in declarations:
        receipt = ref.get("id")
        require(receipt in packages, "unexpected outer Distribution receipt")
        filename, bundle = packages[receipt]
        target = (ref.text or "").strip()
        # productbuild emits a second metadata-only reference for each bundle.
        if not target:
            expected = {"path": str(bundle), "id": bundle_identifier(BUNDLES[bundle]),
                        "CFBundleVersion": VERSION, "CFBundleShortVersionString": VERSION}
            require(receipt not in metadata and ref.attrib == {"id": receipt}
                    and not "".join(ref.itertext()).strip() and len(ref) == 1
                    and ref[0].tag == "bundle-version" and not ref[0].attrib and len(ref[0]) == 1
                    and ref[0][0].tag == "bundle" and not len(ref[0][0]) and ref[0][0].attrib == expected,
                    "outer Distribution metadata reference mismatch")
            metadata.add(receipt)
            continue
        require(receipt not in seen and not len(ref) and ref.get("version") == VERSION
                and ref.get("active", "true") == "true"
                and target.startswith("#") and unquote(target[1:]) == filename,
                "outer Distribution component target or version mismatch")
        seen.add(receipt)
    require(seen == set(packages), "outer Distribution component set mismatch")
    require(metadata == set(packages), "outer Distribution metadata set mismatch")
    return {filename: (receipt, path) for receipt, filename, path in components.values()}


def check_package_info(component, receipt, path):
    package = ET.parse(component / "PackageInfo").getroot()
    require(package.find(".//scripts") is None, f"{component.name}: unexpected install scripts")
    require(package.tag == "pkg-info" and package.attrib == {
        "identifier": receipt, "version": VERSION, "install-location": "/", "auth": "root", "format-version": "2",
        "relocatable": "false", "postinstall-action": "none", "overwrite-permissions": "true",
        "generator-version": package.get("generator-version")}, f"{component.name}: PackageInfo component identity")
    fmt = BUNDLES[path]
    identifier = bundle_identifier(fmt)
    declaration = {"path": "./" + str(path), "id": identifier, "CFBundleVersion": VERSION,
                   "CFBundleShortVersionString": VERSION}
    # pkgbuild upgrades these fixed paths. Only the app also requires strict identifier matching.
    ref = [("bundle", {"id": identifier}, 0)]
    directives = {"bundle-version": ref, "upgrade-bundle": ref, "update-bundle": [], "atomic-update-bundle": [],
                  "strict-identifier": ref if fmt == "Standalone" else [], "relocate": []}
    require([node.tag for node in package] == ["payload", "bundle", *directives]
            and not "".join(package.itertext()).strip() and not len(package[0]) and not len(package[1])
            and set(package[0].attrib) == {"numberOfFiles", "installKBytes"} and package[1].attrib == declaration
            and all(value.isdecimal() for value in package[0].attrib.values())
            and all(not node.attrib and [(item.tag, item.attrib, len(item)) for item in node] == directives[node.tag]
                    for node in package[2:]),
            f"{component.name}: PackageInfo bundle mismatch")


def check_payloads(root, args, sdk_hash, vellum_hash, provider):
    components = check_distribution(root)
    require({entry.name for entry in root.iterdir()} == {"Distribution", *components},
            "unexpected top-level component set")
    found = {}
    for component in root.glob("*.pkg"):
        receipt, expected_bundle = components[component.name]
        require(component.is_dir() and not component.is_symlink(),
                f"{component.name}: invalid component directory")
        require({item.name for item in component.iterdir()} == {"Bom", "PackageInfo", "Payload"}
                and all(item.is_file() and not item.is_symlink()
                        for item in (component / "Bom", component / "PackageInfo")),
                f"{component.name}: unexpected component files")
        payload = component / "Payload"
        check_package_info(component, receipt, expected_bundle)
        # Expansion silently consumes AppleDouble metadata. Inspect every component's BOM.
        members = run("lsbom", "-s", component / "Bom").splitlines()
        require(members and not any(re.search(r"(^|/)\._", path) for path in members),
                f"{component.name}: empty manifest or AppleDouble member")
        require(payload.is_dir() and not payload.is_symlink(), f"missing payload in {component.name}")
        paths = list(payload.rglob("*"))
        require(sorted(Path(p) for p in members if p != ".") == sorted(p.relative_to(payload) for p in paths),
                f"{component.name}: manifest and extracted payload differ")
        for path in paths:
            relative = path.relative_to(payload)
            require(not path.is_symlink() and not path.name.startswith("._"),
                    f"unexpected link or AppleDouble member: {relative}")
            if relative in BUNDLES:
                require(relative == expected_bundle, f"wrong component for {relative}")
                require(path.is_dir() and relative not in found, f"duplicate or invalid {relative}")
                found[relative] = path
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
                require(path.is_file(), f"unsupported payload member: {relative}")
                marker = FORBIDDEN.search(path.read_bytes())
                if marker:
                    raise ValueError(f"forbidden marker {marker[0].decode()} in {relative}")
    missing = [fmt for path, fmt in BUNDLES.items() if path not in found]
    require(not missing, f"missing formats: {missing}")
    for path, fmt in BUNDLES.items():
        check_bundle(found[path], fmt, args, sdk_hash, vellum_hash, provider)
        print(f"PASS: {fmt} payload, provenance and signature")


def validate(args):
    require(re.fullmatch("[0-9a-f]{40}", args.source) and re.fullmatch("[0-9a-f]{40}", args.pulp),
            "expected full source and Pulp commit IDs")
    require(RELEASE_VERSION.fullmatch(args.sdk) and args.sdk not in HELD_SDK_VERSIONS,
            "invalid or held Pulp SDK version")
    require(RELEASE_VERSION.fullmatch(args.vellum_version)
            and tuple(map(int, args.vellum_version.split("."))) >= (0, 2, 13),
            "invalid or held Vellum version")
    require(HEX64.fullmatch(args.sdk_archive_sha256) and HEX64.fullmatch(args.vellum_archive_sha256),
            "expected lowercase SHA-256 SDK and Vellum archive digests")
    require(re.fullmatch("[A-Z0-9]{10}", args.team), "invalid Developer ID team")
    sdk_hash = verified_archive_sha256("Pulp SDK", args.sdk_archive, args.sdk_archive_sha256)
    with tempfile.TemporaryFile() as snapshot:
        vellum_hash = verified_archive_sha256("Vellum SDK", args.vellum_archive, args.vellum_archive_sha256, snapshot)
        provider = archive_provider(snapshot)
    pkg = args.package.resolve(strict=True)
    signature = run("pkgutil", "--check-signature", pkg)
    require(re.search(rf"(?m)^\s*1\. Developer ID Installer: [^\n]+ \({args.team}\)$", signature),
            "unexpected installer signing identity")
    run("xcrun", "stapler", "validate", pkg)
    run("spctl", "--assess", "--type", "install", pkg)
    with tempfile.TemporaryDirectory(prefix="tone3000-v004-") as directory:
        root = Path(directory) / "expanded"
        run("pkgutil", "--expand-full", pkg, root)
        check_payloads(root, args, sdk_hash, vellum_hash, provider)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("package", type=Path)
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
    parser.add_argument("--team", required=True, help="expected Apple Developer ID team")
    try:
        validate(parser.parse_args())
    except (OSError, ValueError, KeyError, TypeError, plistlib.InvalidFileException,
            ET.ParseError, tarfile.TarError, EOFError, subprocess.CalledProcessError) as error:
        sys.exit(f"FAIL: {error}")
    print("PASS: v0.0.4 installer validation")
