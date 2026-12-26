"""Read-only macOS installer checks for the signed, stapled TONE3000 v0.0.4."""
import argparse
import hashlib
import json
import os
import plistlib
import re
import subprocess
import sys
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
# Pulp bridge-exec-off and dev-env-off markers, including stripped provider dylibs.
FORBIDDEN = re.compile(
    rb"register_platform_services_exec_api|execAsync|PULP_DEV_HOT_RELOAD|PULP_RELOAD_LOGIC_PATH|"
    rb"resolve_logic_path|PULP_SKP_CAPTURE_DIR|PULP_TEST_POINTER_DRAG|PULP_PARTIAL_RENDERING_DEBUG|"
    rb"PULP_PARTIAL_REPAINT|PULP_TEST_FORCE_WIN_FRAME_TIMER_FAILURE|PULP_EMBED_GPU_FRAME_STAT|"
    rb"FORGE_MODULAR_TEST_PROMPT|SC_GPU"
)
WRAPTOOL = "/Applications/PACEAntiPiracy/Eden/Fusion/bin/wraptool"


def run(*command):
    return subprocess.check_output(command, text=True)


def require(condition, message):
    if not condition:
        raise ValueError(message)


def unique_fields(pairs):
    obj = dict(pairs)
    require(len(obj) == len(pairs), "duplicate build-info field")
    return obj


def verified_archive_sha256(name, path, approved):
    require(path.is_file() and path.stat().st_size > 0,
            f"{name} archive must be a nonempty file: {path}")
    digest = hashlib.sha256()
    with path.open("rb") as archive:
        for chunk in iter(lambda: archive.read(1024 * 1024), b""):
            digest.update(chunk)
    actual = digest.hexdigest()
    require(actual == approved,
            f"{name} archive SHA-256 mismatch for {path}: expected {approved}, got {actual}")
    print(f"PASS: {name} archive SHA-256 {actual}  {path}")
    return actual


def check_bundle(bundle, fmt, args, sdk_hash, vellum_hash):
    contents = bundle / "Contents"
    info = plistlib.loads((contents / "Info.plist").read_bytes())
    binary = contents / "MacOS" / NAME
    suffix = "" if fmt == "Standalone" else "." + fmt.lower()
    require(info["CFBundleIdentifier"] == BUNDLE_ID + suffix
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

    requirement = (f'anchor apple generic and certificate leaf[subject.OU] = "{args.team}" '
                   'and certificate leaf[field.1.2.840.113635.100.6.1.13] exists')
    run("codesign", "--verify", "--deep", "--strict", "--verbose=2", "-R=" + requirement, bundle)
    if fmt == "AAX":
        run(WRAPTOOL, "verify", "--in", bundle)
    if fmt == "Standalone":
        run("spctl", "--assess", "--type", "execute", bundle)


def expected_component_names():
    return {
        f"{NAME}.au.pkg",
        f"{NAME}.vst3.pkg",
        f"{NAME}.clap.pkg",
        f"{NAME}.aax.pkg",
        f"{NAME}.app.pkg",
    }


def check_distribution(root):
    distribution = root / "Distribution"
    require(distribution.is_file(), "missing outer Distribution manifest")
    document = ET.parse(distribution).getroot()
    require(document.tag == "installer-gui-script"
            and document.findtext("title") == f"TONE3000 {VERSION}",
            "unexpected outer Distribution title or root")
    refs = []
    for ref in document.findall("pkg-ref"):
        if "version" not in ref.attrib:
            continue
        require(ref.get("version") == VERSION,
                "outer Distribution component version mismatch")
        target = (ref.text or "").strip()
        require(target.startswith("#"), "outer Distribution component ref missing target")
        refs.append(Path(unquote(target[1:])).name)
    require(sorted(refs) == sorted(expected_component_names()),
            "outer Distribution component set mismatch")


def check_payloads(root, args, sdk_hash, vellum_hash):
    check_distribution(root)
    found = {}
    for component in root.glob("*.pkg"):
        payload = component / "Payload"
        package = ET.parse(component / "PackageInfo").getroot()
        require(package.get("install-location") == "/" and package.get("version") == VERSION,
                f"{component.name}: unexpected install location or version")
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
                require(path.is_dir() and relative not in found, f"duplicate or invalid {relative}")
                found[relative] = path
            elif path.is_file():
                require(any(parent in BUNDLES for parent in relative.parents), f"extra file: {relative}")
                marker = FORBIDDEN.search(path.read_bytes())
                if marker:
                    raise ValueError(f"forbidden marker {marker[0].decode()} in {relative}")
    require({component.name for component in root.glob("*.pkg")} == expected_component_names(),
            "unexpected top-level component set")
    missing = [fmt for path, fmt in BUNDLES.items() if path not in found]
    require(not missing, f"missing formats: {missing}")
    for path, fmt in BUNDLES.items():
        check_bundle(found[path], fmt, args, sdk_hash, vellum_hash)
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
    vellum_hash = verified_archive_sha256("Vellum SDK", args.vellum_archive, args.vellum_archive_sha256)
    pkg = args.package.resolve(strict=True)
    signature = run("pkgutil", "--check-signature", pkg)
    require(re.search(rf"(?m)^\s*1\. Developer ID Installer: [^\n]+ \({args.team}\)$", signature),
            "unexpected installer signing identity")
    run("xcrun", "stapler", "validate", pkg)
    run("spctl", "--assess", "--type", "install", pkg)
    with tempfile.TemporaryDirectory(prefix="tone3000-v004-") as directory:
        root = Path(directory) / "expanded"
        run("pkgutil", "--expand-full", pkg, root)
        check_payloads(root, args, sdk_hash, vellum_hash)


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
            ET.ParseError, subprocess.CalledProcessError) as error:
        sys.exit(f"FAIL: {error}")
    print("PASS: v0.0.4 installer validation")
