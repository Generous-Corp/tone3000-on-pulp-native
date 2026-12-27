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
# Optional PACE/Fusion envelope paths inside an AAX bundle.
PACE_BUNDLE = Path("Contents/__Pace_Eden.bundle")
PACE_LINK = Path("Contents/Resources/__Pace_Eden/Signatures/codesign.dsig")
PACE_SIGNATURE = PACE_BUNDLE / "Contents/Resources/Signatures/codesign.dsig"
PACE_LINK_TARGET = "../../../__Pace_Eden.bundle/Contents/Resources/Signatures/codesign.dsig"
PACE_ID = "com.paceap.eden.dsig.bundle"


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


def bundle_identifier(fmt):
    return BUNDLE_ID if fmt == "Standalone" else f"{BUNDLE_ID}.{fmt.lower()}"


def check_bundle(bundle, fmt, args, sdk_hash, vellum_hash):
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

    requirement = (f'anchor apple generic and certificate leaf[subject.OU] = "{args.team}" '
                   'and certificate leaf[field.1.2.840.113635.100.6.1.13] exists')
    run("codesign", "--verify", "--deep", "--strict", "--verbose=2", "-R=" + requirement, bundle)
    if fmt == "AAX":
        # Fusion/PACE is an optional copy-protection envelope. An Apple-signed
        # AAX bundle without that envelope remains a valid ordinary AAX release.
        # If any PACE path is present, require the complete envelope and verify it
        # rather than silently accepting a partial or malformed wrapper.
        pace_bundle = bundle / PACE_BUNDLE
        pace_root = bundle / PACE_LINK.parents[1]
        pace_link = bundle / PACE_LINK
        pace_present = pace_bundle.exists() or pace_root.exists() or pace_link.is_symlink()
        if pace_present:
            pace_signature = bundle / PACE_SIGNATURE
            require(pace_bundle.is_dir() and pace_signature.is_file()
                    and pace_link.is_symlink()
                    and os.readlink(pace_link) == PACE_LINK_TARGET,
                    "AAX: incomplete PACE/Fusion envelope")
            run("codesign", "--verify", "--strict", "--verbose=2",
                "-R=" + requirement, pace_bundle)
            run(WRAPTOOL, "verify", "--in", bundle)
        else:
            print("INFO: AAX has no PACE/Fusion envelope; Apple-only AAX accepted")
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
            children = list(ref[0]) if len(ref) == 1 else []
            nested = root / filename / "Payload" / Path(str(bundle)) / PACE_BUNDLE
            expected_child_count = 2 if BUNDLES[bundle] == "AAX" and nested.is_dir() else 1
            require(receipt not in metadata and ref.attrib == {"id": receipt}
                    and not "".join(ref.itertext()).strip() and len(ref) == 1
                    and ref[0].tag == "bundle-version" and not ref[0].attrib
                    and len(children) == expected_child_count
                    and children[0].tag == "bundle" and not len(children[0])
                    and children[0].attrib == expected,
                    "outer Distribution metadata reference mismatch")
            if len(children) == 2:
                require(BUNDLES[bundle] == "AAX" and children[1].tag == "bundle"
                        and not len(children[1]),
                        "outer Distribution nested PACE metadata mismatch")
                try:
                    nested_info = plistlib.loads((nested / "Contents/Info.plist").read_bytes())
                except (OSError, plistlib.InvalidFileException, TypeError):
                    nested_info = {}
                nested_expected = {"path": str(bundle / PACE_BUNDLE),
                                   "id": PACE_ID,
                                   "CFBundleVersion": nested_info.get("CFBundleVersion"),
                                   "CFBundleShortVersionString": nested_info.get(
                                       "CFBundleShortVersionString")}
                require(nested_info.get("CFBundleIdentifier") == PACE_ID
                        and all(value is not None for value in nested_expected.values())
                        and children[1].attrib == nested_expected,
                        "outer Distribution nested PACE metadata mismatch")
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


def check_payloads(root, args, sdk_hash, vellum_hash):
    components = check_distribution(root)
    require({component.name for component in root.glob("*.pkg")} == set(components),
            "unexpected top-level component set")
    found = {}
    for component in root.glob("*.pkg"):
        receipt, expected_bundle = components[component.name]
        require(component.is_dir() and not component.is_symlink(),
                f"{component.name}: invalid component directory")
        payload = component / "Payload"
        package = ET.parse(component / "PackageInfo").getroot()
        require(package.tag == "pkg-info" and package.get("identifier") == receipt
                and package.get("install-location") == "/" and package.get("version") == VERSION,
                f"{component.name}: unexpected component identity, install location or version")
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
            if path.is_symlink():
                # The only permitted link is the standard optional PACE signature
                # link in the AAX payload. Keep every other symlink forbidden and
                # require the link target to resolve inside this extracted payload.
                expected_link = next(bundle_path for bundle_path, bundle_fmt in BUNDLES.items()
                                     if bundle_fmt == "AAX") / PACE_LINK
                target = path.resolve(strict=False)
                require(expected_bundle == next(bundle_path for bundle_path, bundle_fmt in BUNDLES.items()
                                               if bundle_fmt == "AAX")
                        and relative == expected_link
                        and os.readlink(path) == PACE_LINK_TARGET
                        and target.is_file()
                        and target.is_relative_to(payload.resolve()),
                        f"unexpected link or AppleDouble member: {relative}")
                continue
            require(not path.name.startswith("._"),
                    f"unexpected link or AppleDouble member: {relative}")
            if relative in BUNDLES:
                require(relative == expected_bundle, f"wrong component for {relative}")
                require(path.is_dir() and relative not in found, f"duplicate or invalid {relative}")
                found[relative] = path
            elif path.is_file():
                require(any(parent in BUNDLES for parent in relative.parents), f"extra file: {relative}")
                marker = FORBIDDEN.search(path.read_bytes())
                if marker:
                    raise ValueError(f"forbidden marker {marker[0].decode()} in {relative}")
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
