"""Tests use synthetic bundles. No signing, installation or release evidence."""
import hashlib
import json
import os
from argparse import Namespace
from pathlib import Path
import plistlib
import shutil
import struct
import subprocess
import tempfile
import unittest
import zlib
from unittest.mock import patch

import a2_sdk_stamps as stamps
import a2_release_timing as timing_gate
from a2_measured_timing import measured_header, timing_link_blob
import stage_a2_calibration
import stage_v004 as stage
import test_validate_v004 as fixtures
import validate_v004 as gate
from test_verify_sdk_v004 import SDKFixture, write


REHEARSAL_CLIENT = "public.fixture~id_1-2"


def catalog_image(fmt, literals, timing_section=None):
    """One thin arm64 image with a __TEXT,__cstring section for the staged client."""
    text_command_size = 72 + 80
    data_command_size = 72 + 80 if timing_section is not None else 0
    command_size = text_command_size + data_command_size
    offset = 32 + command_size
    data_offset = offset + len(literals)
    header = struct.pack("<8I", 0xfeedfacf, 0x0100000c, 0, 2 if fmt == "Standalone" else 8,
                         1 if timing_section is None else 2, command_size, 0, 0)
    segment = struct.pack("<II16s4Q4I", 0x19, text_command_size, b"__TEXT", 0, 16384,
                          0, offset + len(literals), 5, 5, 1, 0)
    section = struct.pack("<16s16sQQ8I", b"__cstring", b"__TEXT", offset, len(literals),
                          offset, 0, 0, 0, 2, 0, 0, 0)
    if timing_section is None:
        return header + segment + section + literals
    data_segment = struct.pack("<II16s4Q4I", 0x19, data_command_size, b"__DATA_CONST",
                               0x100000000 + data_offset, len(timing_section), data_offset,
                               len(timing_section), 3, 3, 1, 0)
    data_section = struct.pack("<16s16sQQ8I", b"__t3k_a2_timing", b"__DATA_CONST",
                               0x100000000 + data_offset, len(timing_section), data_offset,
                               3, 0, 0, 0, 0, 0, 0)
    return header + segment + section + data_segment + data_section + literals + timing_section


def fixture_png(raw=None, size=1):
    if raw is None:
        raw = (b"\x00" + b"\xff\xff\xff\xff" * size) * size
    elif size != 1 and len(raw) == 5:
        raw = (bytes((raw[0],)) + raw[1:] * size) * size
    return (b"\x89PNG\r\n\x1a\n"
            + png_chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0))
            + png_chunk(b"IDAT", zlib.compress(raw)) + png_chunk(b"IEND", b""))


def png_chunk(kind, payload):
    return (struct.pack(">I", len(payload)) + kind + payload
            + struct.pack(">I", zlib.crc32(kind + payload) & 0xffffffff))


def fixture_png_variant(size=1, color_type=6, bit_depth=8, before_idat=()):
    channels = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[color_type]
    raw = (b"\x00" + bytes(channels * size)) * size
    return (b"\x89PNG\r\n\x1a\n"
            + png_chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, bit_depth,
                                              color_type, 0, 0, 0))
            + b"".join(before_idat)
            + png_chunk(b"IDAT", zlib.compress(raw)) + png_chunk(b"IEND", b""))


def reorder_png(data, order):
    chunks = []
    offset = 8
    while offset < len(data):
        length = int.from_bytes(data[offset:offset + 4], "big")
        end = offset + 12 + length
        chunks.append(data[offset:end])
        offset = end
    return data[:8] + b"".join(chunks[index] for index in order)


def fixture_icns(chunks):
    body = b"".join(tag + struct.pack(">I", 8 + len(payload)) + payload for tag, payload in chunks)
    return b"icns" + struct.pack(">I", 8 + len(body)) + body


def fixture_argb(size):
    payload = bytearray(b"ARGB")
    for _ in range(4):
        remaining = size * size
        while remaining:
            run = min(130, remaining)
            if run >= 3:
                payload.extend((run + 125, 0))
            else:
                payload.extend((run - 1, *([0] * run)))
            remaining -= run
    return bytes(payload)


def fixture_icon(raw=b"\x00\xff\xff\xff\xff", tag=b"ic09"):
    return fixture_icns([(tag, fixture_png(raw, stage.ICNS_PNG_SIZES.get(tag, 512)))])


class CatalogClientChecks(unittest.TestCase):
    def test_only_exact_client_literals_count(self):
        rehearsal = REHEARSAL_CLIENT.encode()
        client = rehearsal + b".other"
        stage.check_catalog_client(catalog_image("AU", client + b"\0"), "AU", client)
        for literals in (b"prefix" + client + b"\0", (client + b"\0") * 2, b"unrelated\0"):
            image = catalog_image("AU", literals) + client + b"\0"
            with self.assertRaisesRegex(ValueError, "configured catalog client"):
                stage.check_catalog_client(image, "AU", client)
        both = client + b"\0" + rehearsal + b"\0"
        with self.assertRaisesRegex(ValueError, "catalog rehearsal fixture"):
            stage.check_catalog_client(catalog_image("AU", both), "AU", client)

    def test_catalog_string_section_must_be_complete_and_in_text(self):
        client = os.urandom(8).hex().encode()
        original = catalog_image("Standalone", client + b"\0")
        section = 32 + 72
        for field, value in ((32 + 64, 2), (section + 16, 0), (section + 40, 0xffffffff),
                             (section + 48, 1), (section + 64, 0)):
            image = bytearray(original)
            struct.pack_into("<I", image, field, value)
            with self.subTest(field=field), self.assertRaisesRegex(ValueError, "string section"):
                stage.check_catalog_client(bytes(image), "Standalone", client)
        for image in (original[:-1], original[:-1] + b"x", original.replace(b"__cstring", b"__missing")):
            with self.assertRaisesRegex(ValueError, "string section"):
                stage.check_catalog_client(image, "Standalone", client)


class PreflightBOMChecks(unittest.TestCase):
    def test_only_appledouble_members_get_fresh_staging_advice(self):
        advice = "expanded: AppleDouble member. On macOS, rerun staging from scratch with /usr/bin/python3."
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory) / "payload"
            root.mkdir()
            for listing, expected in ((".\n./Library/._hidden\n", advice),
                                      ("", "expanded: empty manifest"),
                                      (".\n./extra._file\n", "expanded: manifest and payload differ")):
                with self.subTest(listing=listing), \
                        patch.object(gate, "run", side_effect=["", "", listing]) as run:
                    with self.assertRaises(ValueError) as caught:
                        stage.preflight_bom(root)
                    self.assertEqual(str(caught.exception), expected)
                    self.assertEqual(run.call_count, 3)


class ReleaseVersionChecks(unittest.TestCase):
    def test_strict_parsers_match_parent_at_validation(self):
        provenance = ["source", "sdk", "sdk-archive", "sdk-archive-sha256", "vellum-version",
                      "vellum-archive", "vellum-archive-sha256", "pulp"]
        for module, boundary, first, extra in (
                (stage, "stage", [], ["sdk-prefix", "pulp-source", "build", "build-checksums",
                                     "build-checksums-sha256", "stage"]),
                (gate, "validate", ["package"], ["package-sha256", "team"])):
            args = first + ["--" + key + "=fixture" for key in provenance + extra]
            # Both original parsers use argparse store with default 0.0.4.
            for versions, expected in (((), "0.0.4"), (("0.0.5",), "0.0.5"),
                                       (("0.0.5", "0.0.5"), "0.0.5"),
                                       (("0.0.4", "0.0.5"), "0.0.5"),
                                       (("0.0.5", "0.0.4"), "0.0.4")):
                with self.subTest(boundary=boundary, versions=versions), \
                        patch.object(module, boundary, return_value=None) as call:
                    try:
                        module.main(args + [item for v in versions for item in ("--release-version", v)])
                    except SystemExit as error:
                        self.fail(f"strict parser exited before validation ({error.code})")
                    call.assert_called_once()
                    parsed = call.call_args.args[0]
                    self.assertEqual((parsed.release_class, parsed.release_version), ("strict", expected))

    def test_default_and_explicit_versions(self):
        self.assertEqual(stage.release_version(Namespace()), gate.VERSION)
        self.assertEqual(stage.release_version(Namespace(release_version="0.0.5")), "0.0.5")
        for version in gate.RELEASE_VERSIONS:
            args = Namespace(release_version=version)
            self.assertEqual(stage.release_version(args), gate.expected_release_version(args))

    def test_rejects_versions_outside_installer_policy(self):
        for version in ("0.0.5-dev", "9.9.9", "0.0.3", "0.0.6", "", None):
            with self.subTest(version=version), self.assertRaisesRegex(ValueError, "unsupported installer release version"):
                stage.release_version(Namespace(release_version=version))


class StageChecks(SDKFixture):
    def setUp(self):
        super().setUp()
        # This fixture stages a GPU release; v0.0.4 ships none in production.
        reviewed = patch.dict(stage_a2_calibration.RELEASE_A2_PAIRS, {"0.0.4": ("Mac17,7-26C62-lite.json", "Mac17,7-26C62-full.json")})
        reviewed.start()
        self.addCleanup(reviewed.stop)
        fixture, args = self.fixture, self.args
        args.build = fixture.root / "build"
        args.stage = fixture.root / "stage"
        checker = args.sdk_prefix / "lib/cmake/Pulp/check_control_shipping_artifact.cmake"
        checker.parent.mkdir(parents=True, exist_ok=True)
        checker.write_text("# mocked by StageChecks.check")
        self.pack_sdk()
        # Don't offer another reusable example client for a distribution build.
        self.client = "test." + os.urandom(8).hex()
        self.records = {}
        for fmt, bundle in fixture.bundles.items():
            dest = args.build if fmt == "Standalone" else args.build / fmt
            build = dest / bundle.name
            shutil.copytree(bundle, build)
            record = self.records[fmt] = build / "Contents/Resources/pulp-build-info.json"
            if fmt == "AU":
                path = build / "Contents/Info.plist"
                plist = plistlib.loads(path.read_bytes())
                plist["AudioComponents"] = [dict(type="aufx", subtype="TnPv", manufacturer="Gnrs",
                                                 version=4, sandboxSafe=True, factoryFunction="Tone3000NativeAUFactory")]
                path.write_bytes(plistlib.dumps(plist))
            for name, source in stage.DISTRIBUTION_RESOURCES.items():
                target = record.parent / name
                target.parent.mkdir(exist_ok=True)
                target.write_bytes((stage.SOURCE / source).read_bytes())
            control_fmt = "AUv2" if fmt == "AU" else fmt
            stem = f"Tone3000Native.{control_fmt}.control-shipping"
            inspector = record.parent / "Tone3000Native.inspector-capabilities.json"
            write(inspector, dict(schema="dev.pulp.control/artifact-manifest@1", schema_version=1,
                                  target="Tone3000Native", product_name=gate.NAME, bundle_id=gate.BUNDLE_ID,
                                  profile="production-stripped", endpoint_included=False, capabilities=[]))
            write(record.parent / (stem + ".json"), dict(schema="dev.pulp.control/shipping-artifact@1",
                     schema_version=1, target="Tone3000Native", artifact_target="Tone3000Native_" + fmt,
                     format=control_fmt, platform="darwin", architectures=["arm64"], profile="production-stripped",
                     ordinary_production=True, capability_count=0,
                     control_manifest_sha256=hashlib.sha256(inspector.read_bytes()).hexdigest()))
            write(record.parent / "ThirdPartyNotices.json", dict(schema="pulp.third-party-notices.v1",
                     product=gate.NAME, target="Tone3000Native_" + fmt, format=fmt,
                     sdks=[dict(name="Pulp", version="fixture", license="MIT")], sdks_without_manifest=[],
                     notices=[dict(name="Fixture", version="1", license="MIT", source="",
                                   license_text="Fixture notice: MIT.")]))
            notices = stage.read_record(record.parent / "ThirdPartyNotices.json")
            (record.parent / "ThirdPartyNotices.txt").write_text(stage._third_party_notices_text(notices))
            if fmt != "AAX":
                (record.parent / "AppIcon.icns").write_bytes(fixture_icon())
                if fmt in ("AU", "VST3", "CLAP"):
                    (build / "Contents/PkgInfo").write_bytes(b"BNDL????\n")
            else:
                (build / "Contents/PkgInfo").write_bytes(b"TDMwPTul\n")
                (build / "Contents/Factory Presets").mkdir()
            binary = build / "Contents/MacOS" / gate.NAME
            shipping = record.parent / (stem + ".json")
            inspector_digest = hashlib.sha256(inspector.read_bytes()).hexdigest()
            shipping_digest = hashlib.sha256(shipping.read_bytes()).hexdigest()
            markers = (
                "PULP_CONTROL_PROFILE_PRODUCTION_STRIPPED_V1",
                f"PULP_CONTROL_MANIFEST_SHA256_{inspector_digest}_V1",
                f"PULP_CONTROL_SHIPPING_SHA256_{shipping_digest}_V1",
                f"PULP_CONTROL_ARTIFACT_FORMAT_{control_fmt.upper()}_V1",
                "PULP_CONTROL_ARTIFACT_PLATFORM_DARWIN_V1",
                "PULP_CONTROL_ARTIFACT_ARCH_ARM64_V1",
            )
            literals = "\0".join((*markers, self.client, "")).encode("ascii")
            binary.write_bytes(catalog_image(fmt, literals))
            write(record.parent / (stem + "-report.json"), dict(schema="dev.pulp.control/shipping-report@1",
                     verdict="pass", target="Tone3000Native", format=control_fmt, platform="darwin",
                     architectures=["arm64"], profile="production-stripped", artifact=str(binary.resolve()),
                     artifact_size_bytes=binary.stat().st_size, symbol_scanner="nm", dependency_scanner="otool",
                     architecture_scanner="lipo", packaged_dependency_binaries_scanned=1))
            generated = {
                "ThirdPartyNotices.json": record.parent / "ThirdPartyNotices.json",
                "ThirdPartyNotices.txt": record.parent / "ThirdPartyNotices.txt",
                stem + ".json": shipping,
                "Tone3000Native.inspector-capabilities.json": inspector,
            }
            if fmt != "AAX":
                generated["AppIcon.icns"] = record.parent / "AppIcon.icns"
            for name, source in generated.items():
                if name in ("ThirdPartyNotices.json", "ThirdPartyNotices.txt"):
                    destination = args.build / "pulp-notices" / f"Tone3000Native_{fmt}" / name
                elif name == "AppIcon.icns":
                    destination = args.build / "pulp_icons" / f"Tone3000Native_{fmt}" / name
                elif name == "Tone3000Native.inspector-capabilities.json":
                    destination = args.build / "pulp-inspector-manifests" / "Tone3000Native.json"
                else:
                    destination = args.build / "pulp-control-shipping-manifests" / name
                destination.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(source, destination)
            info = stage.read_record(record)
            info["runtime_pins"] = stage.read_record(self.pins)
            shutil.copyfile(self.provider, build / "Contents/MacOS" / self.provider.name)
            for key in ("archive_sha256", "vellum_version", "vellum_archive_sha256"):
                del info["pulp_sdk"][key]
            if fmt == "AAX":
                info["pulp_sdk"]["archive_sha256"] = None
            write(record, info)
        self.cache = args.build / "CMakeCache.txt"
        self.cache.write_text(f"""CMAKE_HOME_DIRECTORY:INTERNAL={stage.SOURCE / 'native'}
CMAKE_BUILD_TYPE:STRING=Release
CMAKE_OSX_ARCHITECTURES:STRING=arm64
Pulp_DIR:PATH={args.sdk_prefix / 'lib/cmake/Pulp'}
T3K_BUILD_VERSION:STRING=0.0.4
T3K_CATALOG_CLIENT_ID:STRING={self.client}
T3K_REQUIRE_CATALOG_SIGN_IN:BOOL=ON
T3K_AAX_PREVIEW:BOOL=ON
T3K_MACOS_AUV3:BOOL=OFF
T3K_PROCESSOR_ONLY:BOOL=OFF
T3K_FORMAT_TEST_ONLY:BOOL=OFF
PULP_ENABLE_AAX:UNINITIALIZED=ON
""")
        self.pin_executables()

    def pin_executables(self):
        args = self.args
        binaries = [record.parents[1] / "MacOS" / gate.NAME for record in self.records.values()]
        args.build_checksums = self.fixture.root / "governed-build.sha256"
        args.build_checksums.write_text("".join(
            f"{hashlib.sha256(path.read_bytes()).hexdigest()}  {path.relative_to(args.build)}\n" for path in binaries))
        args.build_checksums_sha256 = hashlib.sha256(args.build_checksums.read_bytes()).hexdigest()

    def check(self, inspect=None, extra_member=None, fail_tool=None):
        args = self.args
        payload = None

        def fake_run(*command):
            nonlocal payload
            if command[0] == fail_tool:
                raise subprocess.CalledProcessError(1, command)
            if command[0] == "pkgbuild":
                self.assertNotIn("--sign", command)
                payload = command[command.index("--root") + 1]
                self.assertTrue(all((payload / path).is_dir() for path in gate.BUNDLES))
                self.assertFalse(command[-1].is_relative_to(payload))
                return ""
            if command[0] == "pkgutil":
                self.assertEqual(command[1], "--expand")
                return ""
            if command[0] == "lsbom":
                entries = {"./" + str(p.relative_to(payload)): p for p in payload.rglob("*")}
                if command[1:3] == ("-p", "fmugl"):
                    return "\n".join(f"{name}\t{p.lstat().st_mode:o}\t0\t0\t"
                                     for name, p in {".": payload, **entries}.items())
                paths = list(entries)
                if extra_member:
                    paths.append(extra_member)
                return "\n".join([".", *paths])
            return self.fake_sdk_run(*command)

        with patch.object(gate, "run", side_effect=fake_run) as calls, patch("builtins.print"), \
                patch.object(stage, "check_unsigned", side_effect=inspect) as unsigned, \
                patch.object(stage, "check_shipping_report"):
            stage.stage(args)
        checked = [call.args[0] for call in unsigned.call_args_list]
        self.assertEqual(15, len(checked))
        for bundle in checked[::3]:
            self.assertIn(bundle / "Contents/MacOS" / gate.NAME, checked)
            self.assertIn(bundle / "Contents/MacOS" / self.provider.name, checked)
        self.assertTrue(any("verify" in c.args for c in calls.call_args_list))

    def sync_governed_resource(self, fmt, name):
        control_fmt = "AUv2" if fmt == "AU" else fmt
        source = self.records[fmt].parent / name
        if name in ("ThirdPartyNotices.json", "ThirdPartyNotices.txt"):
            target = self.args.build / "pulp-notices" / f"Tone3000Native_{fmt}" / name
        elif name == "AppIcon.icns":
            target = self.args.build / "pulp_icons" / f"Tone3000Native_{fmt}" / name
        elif name == "Tone3000Native.inspector-capabilities.json":
            target = self.args.build / "pulp-inspector-manifests" / "Tone3000Native.json"
        else:
            target = self.args.build / "pulp-control-shipping-manifests" / name
        shutil.copyfile(source, target)

    def enable_a2_calibration(self, **changes):
        records, _marker = fixtures.calibrated_fixture(
            self.fixture.root.resolve() / "a2-approvals", self.args, "provider-build-20261227",
            stage.read_record(self.pins)["dawn"]["commit"], **changes)
        pins = stage.a2_approval_pins(self.args.a2_calibration_manifest.read_bytes(),
                                      self.args.sdk, self.args.a2_calibration_provider_build)
        timing_bytes = self.args.a2_timing_manifest.read_bytes()
        table = measured_header(timing_bytes, pins, records, self.args.sdk,
                                self.args.a2_calibration_provider_build)
        identity = timing_gate.timing_identity(self.args.a2_calibration_manifest_sha256,
                                               self.args.a2_timing_manifest_sha256, table)
        linked = timing_link_blob(timing_bytes, records, self.args.sdk,
                                  self.args.a2_calibration_provider_build,
                                  self.args.a2_calibration_manifest_sha256,
                                  self.args.a2_timing_manifest_sha256, identity)
        for fmt, record in self.records.items():
            resources = record.parent / stage.A2_RESOURCE_NAME
            resources.mkdir()
            for name, data in records.items():
                (resources / name).write_bytes(data)
            binary = record.parents[1] / "MacOS" / gate.NAME
            image = binary.read_bytes()
            literal_section = 32 + 72
            literal_offset = struct.unpack_from("<I", image, literal_section + 48)[0]
            literal_size = struct.unpack_from("<Q", image, literal_section + 40)[0]
            literals = image[literal_offset:literal_offset + literal_size]
            # Keep the existing catalog image bytes and put the linked timing
            # table in its own real Mach-O DATA_CONST section.
            binary.write_bytes(catalog_image(fmt, literals, linked))
            report = next(record.parent.glob("*.control-shipping-report.json"))
            write(report, dict(stage.read_record(report), artifact_size_bytes=binary.stat().st_size))
        self.pin_executables()
        return self.args.a2_calibration_manifest, records

    def test_uncalibrated_staging_rejects_retained_timing(self):
        for fmt, section, suffix in fixtures.withdrawn_timing_cases(self.fixture.root, self.args):
            with self.subTest(fmt=fmt):
                record = self.records[fmt]
                binary = record.parents[1] / "MacOS" / gate.NAME
                report = next(record.parent.glob("*.control-shipping-report.json"))
                original, original_report = binary.read_bytes(), report.read_bytes()
                # The uncalibrated catalog fixture has a single __cstring section.
                literals = original[32 + 72 + 80:]
                try:
                    binary.write_bytes(catalog_image(fmt, literals + suffix, section))
                    write(report, dict(stage.read_record(report), artifact_size_bytes=binary.stat().st_size))
                    self.pin_executables()
                    with patch.object(self.args, "stage", self.fixture.root / fmt):
                        with self.assertRaisesRegex(ValueError, "retains a withdrawn timing approval"):
                            self.check()
                        self.assertFalse(self.args.stage.exists())
                finally:
                    binary.write_bytes(original)
                    report.write_bytes(original_report)

    def test_approval_requires_matching_compiled_timing_even_after_repinning(self):
        self.enable_a2_calibration()
        binary = self.records["CLAP"].parents[1] / "MacOS" / gate.NAME
        data = bytearray(binary.read_bytes())
        data[-2] = ord("1") if data[-2] != ord("1") else ord("0")
        binary.write_bytes(data)
        self.pin_executables()
        with self.assertRaisesRegex(ValueError, "mismatched timing approval"):
            self.check()
        self.assertFalse(self.args.stage.exists())

    def test_approval_rejects_missing_or_replaced_timing(self):
        self.enable_a2_calibration()
        for field in ("a2_timing_manifest", "a2_timing_manifest_sha256"):
            with self.subTest(field=field), patch.object(self.args, field, None):
                with self.assertRaisesRegex(ValueError, "independently approved timing manifest"):
                    self.check()
        self.args.a2_timing_manifest.write_bytes(b"{}")
        with self.assertRaisesRegex(ValueError, "timing manifest SHA-256 mismatch"):
            self.check()
        self.assertFalse(self.args.stage.exists())

    def test_wrong_calibration_pulp_revision_even_with_matching_hashes(self):
        self.enable_a2_calibration(pulp="f" * 40)
        with self.assertRaisesRegex(ValueError, "Pulp and Dawn revisions"):
            self.check()

    def test_wrong_calibration_dawn_revision_even_with_matching_hashes(self):
        self.enable_a2_calibration(record_dawn="e" * 40)
        with self.assertRaisesRegex(ValueError, "Pulp and Dawn revisions"):
            self.check()

    def test_a2_resources_remain_strictly_rejected_without_opt_in(self):
        resources = self.records["AU"].parent / stage.A2_RESOURCE_NAME
        resources.mkdir()
        (resources / "Model1,1-123A4-lite.json").write_bytes(b"opaque")
        with self.assertRaisesRegex(ValueError, "unexpected distribution resource"):
            self.check()
        self.assertFalse(self.args.stage.exists())

    def test_read_a2_pins_rejects_consistently_pinned_other_target(self):
        manifest, _ = self.enable_a2_calibration()
        pins, _ = stage.read_a2_pins(self.args)
        self.assertEqual(set(pins), set(stage_a2_calibration.RELEASE_A2_PAIRS["0.0.4"]))
        data = json.loads(manifest.read_bytes())
        for row in data["records"]:
            row["filename"] = row["filename"].replace("Mac17,7-26C62", "Mac9,6-25A100a")
        manifest.write_text(json.dumps(data))
        self.args.a2_calibration_manifest_sha256 = hashlib.sha256(manifest.read_bytes()).hexdigest()
        with self.assertRaisesRegex(ValueError, "inventory must be exactly"):
            stage.read_a2_pins(self.args)
        with patch.dict(stage_a2_calibration.RELEASE_A2_PAIRS,
                        {"0.0.4": tuple(row["filename"] for row in data["records"])}):
            pins, _ = stage.read_a2_pins(self.args)
            self.assertEqual(set(pins), {row["filename"] for row in data["records"]})

    def test_a2_manifest_requires_all_three_pins(self):
        manifest, _ = self.enable_a2_calibration()
        for field in ("a2_calibration_manifest", "a2_calibration_manifest_sha256",
                      "a2_calibration_provider_build"):
            value = getattr(self.args, field)
            setattr(self.args, field, "")
            with self.subTest(field=field), self.assertRaisesRegex(ValueError, "A2 calibration requires"):
                self.check()
            self.assertFalse(self.args.stage.exists())
            setattr(self.args, field, value)

    def test_a2_manifest_digest_is_verified_before_parsing(self):
        self.enable_a2_calibration()
        self.args.a2_calibration_manifest_sha256 = "0" * 64
        with patch.object(stage, "a2_approval_pins", side_effect=AssertionError("parsed stale manifest")):
            with self.assertRaisesRegex(ValueError, "manifest SHA-256 mismatch"):
                self.check()
        self.assertFalse(self.args.stage.exists())

    def test_a2_manifest_sdk_and_provider_pins_are_exact(self):
        self.enable_a2_calibration()
        manifest = self.args.a2_calibration_manifest
        original = manifest.read_bytes()
        value = json.loads(original)
        for field, expected in (("sdk_version", "other-sdk"), ("provider_build", "other-provider")):
            changed = dict(value, **{field: expected})
            manifest.write_text(json.dumps(changed, sort_keys=True, separators=(",", ":")))
            self.args.a2_calibration_manifest_sha256 = hashlib.sha256(manifest.read_bytes()).hexdigest()
            with self.subTest(field=field), self.assertRaisesRegex(ValueError, "approval manifest does not match"):
                self.check()
            self.assertFalse(self.args.stage.exists())
        manifest.write_bytes(original)
        self.args.a2_calibration_manifest_sha256 = hashlib.sha256(original).hexdigest()

    def test_a2_records_are_identical_across_all_formats_and_receipted(self):
        manifest, records = self.enable_a2_calibration()
        self.check()
        receipt_path = self.args.stage.with_name(self.args.stage.name + ".a2-calibration-receipt.json")
        self.assertTrue(receipt_path.is_file())
        receipt = json.loads(receipt_path.read_bytes())
        self.assertEqual(receipt["schema"], "tone3000.a2-calibration-staging-receipt.v2")
        self.assertEqual(receipt["manifest_sha256"], self.args.a2_calibration_manifest_sha256)
        self.assertEqual(receipt["manifest_name"], manifest.name)
        self.assertEqual(receipt["provider_build"], self.args.a2_calibration_provider_build)
        self.assertEqual(receipt["interpretation"], "calibration and measured timing verified")
        self.assertEqual(receipt["timing_manifest_sha256"], self.args.a2_timing_manifest_sha256)
        self.assertEqual(receipt["dawn_revision"], stage.read_record(self.pins)["dawn"]["commit"])
        self.assertEqual([item["format"] for item in receipt["formats"]],
                         [fmt for _, fmt in gate.BUNDLES.items()])
        expected = [{"filename": name, "sha256": hashlib.sha256(data).hexdigest(),
                     "size_bytes": len(data)} for name, data in sorted(records.items())]
        for item in receipt["formats"]:
            self.assertEqual(item["records"], expected)
            resource_root = self.args.stage / item["resource_path"]
            # The installer verifier must consume the actual staging inventory.
            gate.check_resource_inventory(resource_root.parents[2], item["format"],
                                          a2_enabled=True, pace_enabled=False)
            self.assertEqual(sorted(path.name for path in resource_root.iterdir()), sorted(records))

    def test_staging_retains_preexisting_temporary_receipt(self):
        self.enable_a2_calibration()
        name = self.args.stage.name + ".a2-calibration-receipt.json"
        other = self.args.stage.with_name("." + name + ".tmp")
        other.write_bytes(b"belongs to another preparation")
        self.check()
        self.assertTrue(self.args.stage.is_dir())
        self.assertEqual(other.read_bytes(), b"belongs to another preparation")

    def test_concurrent_receipt_creation_does_not_replace_existing_receipt(self):
        self.enable_a2_calibration()
        receipt = self.args.stage.with_name(self.args.stage.name + ".a2-calibration-receipt.json")
        original = stage.publish_stage

        def publish(payload, destination):
            original(payload, destination)
            if destination == self.args.stage.resolve():
                receipt.write_bytes(b"already published by another preparation")

        with patch.object(stage, "publish_stage", side_effect=publish), self.assertRaises(FileExistsError):
            self.check()
        self.assertEqual(receipt.read_bytes(), b"already published by another preparation")
        self.assertFalse(self.args.stage.exists())

    def test_a2_receipt_failure_rolls_back_new_stage(self):
        self.enable_a2_calibration()
        receipt_path = self.args.stage.with_name(self.args.stage.name + ".a2-calibration-receipt.json")
        original = stage.publish_stage

        def fail_receipt(source, destination):
            if destination == receipt_path.resolve():
                raise OSError("receipt filesystem failure")
            original(source, destination)

        with patch.object(stage, "publish_stage", side_effect=fail_receipt), \
                self.assertRaisesRegex(OSError, "receipt filesystem failure"):
            self.check()
        self.assertFalse(self.args.stage.exists())
        self.assertFalse(receipt_path.exists())
        self.assertFalse(receipt_path.with_name("." + receipt_path.name + ".tmp").exists())

    def test_tampered_published_receipt_rolls_back_both_outputs_and_allows_retry(self):
        self.enable_a2_calibration()
        receipt = self.args.stage.with_suffix(".a2-calibration-receipt.json").resolve()
        original = stage.publish_stage

        def tamper(source, destination):
            original(source, destination)
            if destination == receipt:
                destination.write_bytes(b"changed after rename")

        with patch.object(stage, "publish_stage", side_effect=tamper), \
                self.assertRaisesRegex(ValueError, "receipt changed during write"):
            self.check()
        self.assertFalse(os.path.lexists(self.args.stage))
        self.assertFalse(os.path.lexists(receipt))
        self.assertFalse(list(self.fixture.root.glob(".tone3000-stage-*")))
        self.check()
        self.assertTrue(receipt.is_file())

    def test_replaced_receipt_with_identical_bytes_is_preserved(self):
        self.enable_a2_calibration()
        receipt = self.args.stage.with_suffix(".a2-calibration-receipt.json").resolve()
        original = stage.publish_stage
        replacement = self.fixture.root / "replacement"
        replacement.touch()
        identity = replacement.stat()

        def replace(source, destination):
            original(source, destination)
            if destination == receipt:
                replacement.write_bytes(receipt.read_bytes())
                replacement.replace(receipt)

        with patch.object(stage, "publish_stage", side_effect=replace), self.assertRaises(ValueError):
            self.check()
        self.assertTrue(os.path.samestat(identity, receipt.lstat()))
        self.assertFalse(os.path.lexists(self.args.stage))
        self.assertFalse(list(self.fixture.root.glob(".tone3000-stage-*")))

    def test_rollback_preserves_replacement_payload(self):
        self.enable_a2_calibration()
        payload = self.args.stage.resolve()
        receipt = payload.with_suffix(".a2-calibration-receipt.json")
        original = stage.publish_stage

        def replace(source, destination):
            original(source, destination)
            if destination == receipt:
                payload.rename(self.fixture.root / "moved")
                payload.mkdir()
                (payload / "other").write_bytes(b"another preparation")
                receipt.write_bytes(b"changed after rename")

        with patch.object(stage, "publish_stage", side_effect=replace), self.assertRaises(ValueError):
            self.check()
        self.assertEqual((payload / "other").read_bytes(), b"another preparation")
        self.assertFalse(os.path.lexists(receipt))
        self.assertFalse(list(self.fixture.root.glob(".tone3000-stage-*")))

    def test_replacement_during_rollback_is_not_cleaned_with_scratch(self):
        self.enable_a2_calibration()
        payload = self.args.stage.resolve()
        receipt = payload.with_suffix(".a2-calibration-receipt.json")
        original = stage.publish_stage

        def race(source, destination):
            if destination == receipt:
                raise OSError("receipt filesystem failure")
            if source == payload:
                payload.rename(self.fixture.root / "moved")
                payload.mkdir()
                (payload / "other").write_bytes(b"another preparation")
            original(source, destination)

        with patch.object(stage, "publish_stage", side_effect=race), \
                self.assertRaisesRegex(OSError, "receipt filesystem failure"):
            self.check()
        self.assertEqual((payload / "other").read_bytes(), b"another preparation")
        self.assertFalse(os.path.lexists(receipt))
        self.assertFalse(list(self.fixture.root.glob(".tone3000-stage-*")))

    def test_a2_missing_extra_replaced_and_aliased_records_fail(self):
        _, records = self.enable_a2_calibration()
        cases = (
            ("missing", lambda path: (path / next(iter(records))).unlink(), "missing approved records"),
            ("extra", lambda path: (path / "Model1,1-123A4-extra.json").write_bytes(b"extra"), "unexpected entries"),
            ("replaced", lambda path: (path / next(iter(records))).write_bytes(b"replaced"), "SHA-256 mismatch"),
        )
        for label, mutate, error in cases:
            with self.subTest(case=label):
                path = self.records["AU"].parent / stage.A2_RESOURCE_NAME
                mutate(path)
                with self.assertRaisesRegex(ValueError, error):
                    self.check()
                self.assertFalse(self.args.stage.exists())
                for name, data in records.items():
                    (path / name).write_bytes(data)
                extra = path / "Model1,1-123A4-extra.json"
                if extra.exists():
                    extra.unlink()
        path = self.records["AU"].parent / stage.A2_RESOURCE_NAME
        alias = path / "alias"
        os.link(path / next(iter(records)), alias)
        with self.assertRaisesRegex(ValueError, "unexpected entries|regular file"):
            self.check()
        self.assertFalse(self.args.stage.exists())
        alias.unlink()
        (path / next(iter(records))).unlink()
        (path / next(iter(records))).symlink_to(next(iter(records)))
        with self.assertRaisesRegex(ValueError, "unexpected entries|record|unexpected link"):
            self.check()
        self.assertFalse(self.args.stage.exists())

    def test_staged_copies_preserve_every_original_field_and_pass_final_provenance(self):
        before = {fmt: path.read_bytes() for fmt, path in self.records.items()}
        self.check()
        for path, fmt in gate.BUNDLES.items():
            self.assertEqual(before[fmt], self.records[fmt].read_bytes())
            expected = json.loads(before[fmt])
            expected["pulp_sdk"].update(archive_sha256=self.args.sdk_archive_sha256,
                                        vellum_version="0.2.13",
                                        vellum_archive_sha256=self.args.vellum_archive_sha256)
            info = stage.read_record(self.args.stage / path / "Contents/Resources/pulp-build-info.json")
            self.assertEqual(expected, info)
            gate.check_build_info(info, fmt, self.args, self.args.sdk_archive_sha256, self.args.vellum_archive_sha256)
        with self.assertRaisesRegex(ValueError, "already exists"):
            self.check()

    def test_complete_matching_records_are_byte_preserved(self):
        for original in self.records.values():
            info = stage.read_record(original)
            info["pulp_sdk"].update(archive_sha256=self.args.sdk_archive_sha256,
                                    vellum_version=self.args.vellum_version,
                                    vellum_archive_sha256=self.args.vellum_archive_sha256)
            original.write_text(json.dumps(info, separators=(",", ":")))
        with patch.object(stage, "write_staged_record", side_effect=AssertionError("already complete")):
            self.check()
        for relative, fmt in gate.BUNDLES.items():
            staged = self.args.stage / relative / "Contents/Resources/pulp-build-info.json"
            self.assertEqual(staged.read_bytes(), self.records[fmt].read_bytes())

    def test_inconsistent_or_appledouble_preflight_leaves_no_staging_tree(self):
        for member, error in (("./Library/._hidden", "AppleDouble"), ("./extra", "manifest"),
                              ("./Applications", "manifest")):
            with self.subTest(member=member), self.assertRaisesRegex(ValueError, error):
                self.check(extra_member=member)
            self.assertFalse(self.args.stage.exists())

    def test_packaging_errors_prevent_staging(self):
        for tool in ("pkgbuild", "pkgutil", "lsbom"):
            with self.subTest(tool=tool), self.assertRaises(subprocess.CalledProcessError):
                self.check(fail_tool=tool)
            self.assertFalse(self.args.stage.exists())

    @unittest.skipUnless(all(shutil.which(tool) for tool in ("pkgbuild", "pkgutil", "lsbom", "xattr")),
                         "requires macOS installer tools")
    def test_native_bom_accepts_clean_payload(self):
        root = self.fixture.root / "native-clean" / "payload"
        root.mkdir(parents=True)
        (root / "example").write_bytes(b"test")
        if "com.apple.provenance" in gate.run("xattr", "-r", root):
            self.skipTest("run in a clean SSH session with /usr/bin/python3 for a clean native BOM")
        with patch("builtins.print"):
            stage.preflight_bom(root)

    @unittest.skipUnless(all(shutil.which(tool) for tool in ("pkgbuild", "pkgutil", "lsbom", "xattr")),
                         "requires macOS installer tools")
    def test_native_bom_rejects_serialized_metadata(self):
        root = self.fixture.root / "native-metadata" / "payload"
        root.mkdir(parents=True)
        item = root / "example"
        item.write_bytes(b"test")
        gate.run("xattr", "-w", "com.generouscorp.test", "data", item)
        with self.assertRaisesRegex(ValueError, "AppleDouble member.*from scratch with /usr/bin/python3"):
            stage.preflight_bom(root)

    def test_both_cmake_aax_settings_are_required(self):
        project = (stage.SOURCE / "native/CMakeLists.txt").read_text()
        self.assertIn("option(T3K_AAX_PREVIEW ", project)
        self.assertIn("if(T3K_AAX_PREVIEW AND NOT PULP_HAS_AAX)", project)
        cache = self.cache.read_text()
        for original, replacement in (("PULP_ENABLE_AAX:UNINITIALIZED=ON", "PULP_ENABLE_AAX:BOOL=OFF"),
                                      ("PULP_ENABLE_AAX:UNINITIALIZED=ON", ""),
                                      ("T3K_AAX_PREVIEW:BOOL", "T3K_AAX_PREVIEW:UNINITIALIZED"),
                                      ("T3K_REQUIRE_CATALOG_SIGN_IN:BOOL", "T3K_REQUIRE_CATALOG_SIGN_IN:UNINITIALIZED")):
            with self.subTest(setting=original), self.assertRaisesRegex(ValueError, "CMake setting"):
                self.cache.write_text(cache.replace(original, replacement))
                self.check()
            self.assertFalse(self.args.stage.exists())

    def test_installed_sdk_accepts_its_two_legitimate_aax_switch_forms_only(self):
        initial = self.cache.read_text()
        for kind in ("BOOL", "UNINITIALIZED", "STRING", "INTERNAL", ""):
            self.cache.write_text(initial.replace("PULP_ENABLE_AAX:UNINITIALIZED", "PULP_ENABLE_AAX:" + kind))
            with self.subTest(kind=kind):
                if kind in ("BOOL", "UNINITIALIZED"):
                    stage.verify_build_configuration(self.args)
                else:
                    with self.assertRaisesRegex(ValueError, "PULP_ENABLE_AAX"):
                        stage.verify_build_configuration(self.args)

    def _set_v005_a2_cache(self, *settings):
        self.args.release_version = "0.0.5"
        cache = "\n".join(line for line in self.cache.read_text().splitlines()
                             if not line.startswith(("T3K_REQUIRE_A2_PROVIDER:", "_t3k_a2_api:"))) + "\n"
        cache = cache.replace(
            "T3K_BUILD_VERSION:STRING=0.0.4", "T3K_BUILD_VERSION:STRING=0.0.5")
        self.cache.write_text(cache + "".join(setting + "\n" for setting in settings))

    def test_v004_does_not_require_a2_provider_cache_settings(self):
        stage.verify_build_configuration(self.args)

    def prepare_preview(self):
        self._set_v005_a2_cache("T3K_REQUIRE_A2_PROVIDER:BOOL=ON", "_t3k_a2_api:INTERNAL=1")
        for fmt, record in self.records.items():
            info = stage.read_record(record)
            info["product"]["version"] = "0.0.5"
            write(record, info)
            path = record.parents[1] / "Info.plist"
            plist = plistlib.loads(path.read_bytes())
            plist.update(CFBundleVersion="0.0.5", CFBundleShortVersionString="0.0.5")
            if fmt == "AU":
                plist["AudioComponents"][0]["version"] = 5
            path.write_bytes(plistlib.dumps(plist))
        pins = fixtures.preview_fixture(self, self.args, [p.parent for p in self.records.values()])
        for fmt, record in self.records.items():
            binary = record.parents[1] / "MacOS" / gate.NAME
            literals = binary.read_bytes()[32 + 72 + 80:]
            image = catalog_image(fmt, literals, fixtures.preview_payload(self.args))
            binary.write_bytes(image.replace(b"__t3k_a2_timing\0", b"__t3k_a2_preview"))
            report = next(record.parent.glob("*.control-shipping-report.json"))
            write(report, dict(stage.read_record(report), artifact_size_bytes=binary.stat().st_size))
        self.pin_executables()
        with self.cache.open("a") as output:
            output.write(f"T3K_A2_PREVIEW_MANIFEST:FILEPATH={self.args.preview_manifest}\n"
                         f"T3K_A2_PREVIEW_MANIFEST_SHA256:STRING={self.args.preview_manifest_sha256}\n"
                         f"T3K_A2_PREVIEW_PROVIDER_BUILD:STRING={stage.preview_records.PROVIDER}\n"
                         "T3K_A2_CALIBRATION_MANIFEST:STRING=\n"
                         "T3K_A2_CALIBRATION_MANIFEST_SHA256:STRING=\n"
                         "T3K_A2_CALIBRATION_PROVIDER_BUILD:STRING=\n"
                         "T3K_A2_TIMING_MANIFEST:STRING=\n"
                         "T3K_A2_TIMING_MANIFEST_SHA256:STRING=\n"
                         "T3K_A2_ADMISSION_RENDERER:BOOL=OFF\n")
        return pins

    def test_preview_cache_fields_individually(self):
        self.prepare_preview()
        valid = self.cache.read_text()
        stage.preview_records.check_cache(self.args)
        entries = [line for line in valid.splitlines() if line.startswith("T3K_A2_")]
        self.assertEqual(len(entries), 9)
        for line in entries:
            key, setting = line.split(":", 1)
            kind, value = setting.split("=", 1)
            for defect, bad in (("missing", ""), ("duplicate", line + "\n" + line),
                                ("unused", f"{key}:UNINITIALIZED={value}"),
                                ("mistyped", f"{key}:PATH={value}"),
                                ("different", f"{key}:{kind}={value}x")):
                self.cache.write_text(valid.replace(line + "\n", bad + "\n"))
                with self.subTest(key=key, defect=defect), self.assertRaisesRegex(ValueError, key):
                    stage.preview_records.check_cache(self.args)
        self.cache.write_text(valid.replace("T3K_A2_TIMING_MANIFEST:STRING=", "T3K_A2_TIMING_MANIFEST:STRING=x"))
        with self.fixture.successor_sdk_approval(), self.assertRaisesRegex(ValueError, "T3K_A2_TIMING_MANIFEST"):
            self.check()

    def test_distribution_cache_uses_only_physical_lines(self):
        self.prepare_preview()
        valid = self.cache.read_text() + "T3K_PREVIEW_TEST_COMMIT:STRING=\n"
        for ending in ("\n", "\r\n"):
            self.cache.write_bytes(valid.replace("\n", ending).encode())
            with self.subTest(ending=ending):
                stage.preview_records.check_cache(self.args)
                stage.verify_build_configuration(self.args)
                with patch.object(stage, "governed_checksums", side_effect=StopIteration), \
                        self.assertRaises(StopIteration):
                    stage.stage(self.args)
        with patch.object(stage, "governed_checksums", side_effect=AssertionError("reached checksums")):
            for separator in ("\r", "\v", "\f", "\x1c", "\x1d", "\x1e", "\x85", "\u2028", "\u2029"):
                for key in ("T3K_PREVIEW_TEST_COMMIT", "T3K_A2_TIMING_MANIFEST"):
                    empty = key + ":STRING="
                    self.assertEqual(valid.count(empty), 1)
                    self.cache.write_bytes(valid.replace(empty, empty + separator + "deadbee").encode())
                    for validate in (stage.preview_records.check_cache, stage.verify_build_configuration,
                                     stage.stage):
                        with self.subTest(separator=separator, key=key, validator=validate.__name__), \
                                self.assertRaisesRegex(ValueError, "invalid CMake cache line separator"):
                            validate(self.args)
        self.assertFalse(os.path.lexists(self.args.stage))

    def test_strict_distribution_cache_excludes_private_test_commit(self):
        valid = self.cache.read_text()
        empty = "T3K_PREVIEW_TEST_COMMIT:STRING="
        for policy in (None, "strict"):
            if policy is not None:
                self.args.release_class = policy
            for entry in ("", empty):
                self.cache.write_text(valid + entry + "\n")
                stage.verify_build_configuration(self.args)
            for entry in (empty + "deadbee", empty + "\n" + empty, "T3K_PREVIEW_TEST_COMMIT=deadbee",
                          empty + "\vdeadbee"):
                self.cache.write_text(valid + entry + "\n")
                with patch.object(stage, "governed_checksums", side_effect=AssertionError("reached checksums")):
                    for validate in (stage.verify_build_configuration, stage.stage):
                        with self.subTest(policy=policy, entry=entry, validator=validate.__name__), \
                                self.assertRaisesRegex(ValueError, "T3K_PREVIEW_TEST_COMMIT|line separator"):
                            validate(self.args)
        self.assertFalse(os.path.lexists(self.args.stage))

    def test_strict_distribution_staging_refuses_private_images(self):
        self.enable_a2_calibration()
        for fmt, record in self.records.items():
            binary = record.parents[1] / "MacOS" / gate.NAME
            report = next(record.parent.glob("*.control-shipping-report.json"))
            clean, original_report = binary.read_bytes(), report.read_bytes()
            binary.write_bytes(clean + b"0.0.5 preview test 6dc5ca9\0")
            write(report, dict(stage.read_record(report), artifact_size_bytes=binary.stat().st_size))
            self.pin_executables()
            dest = self.fixture.root / fmt
            with self.subTest(fmt=fmt), patch.object(self.args, "stage", dest):
                with self.assertRaisesRegex(ValueError, "private preview test label"):
                    self.check()
                self.assertFalse(os.path.lexists(dest))
            binary.write_bytes(clean)
            report.write_bytes(original_report)

    def test_preview_distribution_cache_excludes_private_test_commit(self):
        self.prepare_preview()
        valid = self.cache.read_text()
        key = "T3K_PREVIEW_TEST_COMMIT"
        empty = f"{key}:STRING="
        populated = empty + "deadbee"
        for entry in ("", empty, f"{key}_OTHER:STRING=example", f"// {populated}"):
            self.cache.write_text(valid + entry + "\n")
            with self.subTest(entry=entry):
                stage.preview_records.check_cache(self.args)
                stage.verify_build_configuration(self.args)
                with patch.object(stage, "governed_checksums", side_effect=StopIteration), \
                        self.assertRaises(StopIteration):
                    stage.stage(self.args)
        with patch.object(stage, "governed_checksums", side_effect=AssertionError("reached checksums")):
            for entry in (populated, empty + " ", f"{empty}\n{empty}", f"{empty}\n{populated}",
                          f"{populated}\n{empty}", f"{key}=", f"{key}=deadbee", f'"{key}"=deadbee',
                          f"{key}:UNINITIALIZED=", f"{key}:BOOL=OFF", f'  "{key}":STRING=deadbee'):
                self.cache.write_text(valid + entry + "\n")
                for validate in (stage.preview_records.check_cache, stage.verify_build_configuration,
                                 stage.stage):
                    with self.subTest(validator=validate.__name__, entry=entry), \
                            self.assertRaisesRegex(ValueError, key):
                        validate(self.args)
        self.assertFalse(os.path.lexists(self.args.stage))

    def test_preview_cache_rejects_extra_release_settings(self):
        self.prepare_preview()
        valid = self.cache.read_text()
        for validate in (stage.preview_records.check_cache, stage.verify_build_configuration):
            self.cache.write_text(valid)
            validate(self.args)
            for extra in ("T3K_A2_PREVIEW_MANIFEST_SHA25:UNINITIALIZED=/stale.json",
                          "T3K_A2_TIMING_MANIFEST_PATH:UNINITIALIZED=/unused.json",
                          "T3K_A2_PREVIEW_UNUSED:STRING=ignored",
                          "T3K_A2_CALIBRATION_EXTRA:STRING=",
                          "T3K_A2_ADMISSION_RENDER:BOOL=OFF",
                          '"T3K_A2_PREVIEW_OLD":STRING=ignored',
                          "  T3K_A2_TIMING_UNUSED:INTERNAL=1",
                          "T3K_A2_ADMISSION:STRING=unused"):
                self.cache.write_text(valid + extra + "\n")
                with self.subTest(validator=validate.__name__, extra=extra), \
                        self.assertRaisesRegex(ValueError, "unexpected A2 release setting"):
                    validate(self.args)

    def test_preview_rejects_untyped_namespace_roots_before_checksums(self):
        self.prepare_preview()
        valid = self.cache.read_text()
        with patch.object(stage, "governed_checksums", side_effect=AssertionError("reached checksums")):
            for root in ("PREVIEW", "CALIBRATION", "TIMING", "ADMISSION"):
                name = "T3K_A2_" + root
                for key in (name, f'"{name}"'):
                    for value in ("unused", "", "stale:path=old"):
                        extra = f"{key}={value}"
                        self.cache.write_text(valid + extra + "\n")
                        for validate in (stage.preview_records.check_cache, stage.verify_build_configuration,
                                         stage.stage):
                            with self.subTest(validator=validate.__name__, extra=extra), \
                                    self.assertRaisesRegex(ValueError, "unexpected A2 release setting"):
                                validate(self.args)
        self.assertFalse(os.path.lexists(self.args.stage))

    def test_preview_cache_allows_unrelated_settings_and_preserves_strict(self):
        self.prepare_preview()
        with self.cache.open("a") as output:
            output.write("T3K_A2_PROVIDER_API_AVAILABLE:BOOL=ON\n"
                         "T3K_A2_PREVIEWER_THEME:STRING=dark\n"
                         "T3K_A2_PREVIEWMANIFEST:STRING=x\n"
                         "T3K_A2_TIMINGS_X:BOOL=ON\n"
                         "OTHER_T3K_A2_TIMING_OPTION:STRING=T3K_A2_PREVIEW_UNUSED\n"
                         "// T3K_A2_CALIBRATION_UNUSED:STRING=example\n"
                         "# T3K_A2_ADMISSION_UNUSED:BOOL=OFF\n")
        stage.preview_records.check_cache(self.args)
        stage.verify_build_configuration(self.args)
        with patch.object(stage, "governed_checksums", side_effect=StopIteration), self.assertRaises(StopIteration):
            stage.stage(self.args)
        with self.cache.open("a") as output:
            output.write("T3K_A2_PREVIEW_UNUSED:STRING=ignored\n")
        for policy in ("strict", None):
            with self.subTest(policy=policy):
                if policy is None:
                    del self.args.release_class
                else:
                    self.args.release_class = policy
                stage.verify_build_configuration(self.args)

    def test_preview_staging_rejects_unused_cache_setting(self):
        self.prepare_preview()
        with self.cache.open("a") as output:
            output.write("T3K_A2_PREVIEW_MANIFEST_SHA25:UNINITIALIZED=/stale.json\n")
        with self.fixture.successor_sdk_approval(), self.assertRaisesRegex(ValueError, "unexpected A2 release setting"):
            self.check()
        self.assertFalse(os.path.lexists(self.args.stage))

    def test_preview_staging_refuses_nonrelease_images_in_each_format(self):
        self.prepare_preview()
        with self.cache.open("a") as output:
            output.write("T3K_PREVIEW_TEST_COMMIT:STRING=\n")
        with self.fixture.successor_sdk_approval():
            for fmt, record in self.records.items():
                binary = record.parents[1] / "MacOS" / gate.NAME
                clean = binary.read_bytes()
                report = next(record.parent.glob("*.control-shipping-report.json"))
                # Keep the catalog, identity and governed digests valid with a private label in __cstring.
                literals = clean[32 + 2 * (72 + 80):-len(fixtures.preview_payload(self.args))]
                labeled = catalog_image(fmt, literals + b"0.0.5 preview test deadbee\0",
                                        fixtures.preview_payload(self.args))
                labeled = labeled.replace(b"__t3k_a2_timing\0", b"__t3k_a2_preview")
                for invalid, message in (
                        (labeled, "private preview test label"),
                        (clean + b"T3K-A2-STRICT-CALIBRATION-v1\0", "compiled A2 calibration"),
                        (clean.replace(self.args.preview_manifest_sha256.encode(), b"f" * 64), "linked A2 preview"),
                        (clean + b"__t3k_a2_timing", "timing approval")):
                    binary.write_bytes(invalid)
                    write(report, dict(stage.read_record(report), artifact_size_bytes=len(invalid)))
                    self.pin_executables()
                    dest = self.fixture.root / (fmt + "-" + message)
                    with self.subTest(fmt=fmt, message=message), patch.object(self.args, "stage", dest):
                        with self.assertRaisesRegex(ValueError, message):
                            self.check()
                        self.assertFalse(os.path.lexists(dest))
                binary.write_bytes(clean)
                write(report, dict(stage.read_record(report), artifact_size_bytes=len(clean)))

    def test_preview_stages_only_the_reviewed_files_in_all_five(self):
        pins = self.prepare_preview()
        with self.fixture.successor_sdk_approval():
            for fmt, record in self.records.items():
                target = record.parent / "A2Calibration" / next(iter(pins))
                original = target.read_bytes()
                target.write_bytes(b"stale")
                with self.subTest(fmt=fmt), self.assertRaisesRegex(ValueError, "preview record SHA"):
                    self.check()
                self.assertFalse(self.args.stage.exists())
                target.write_bytes(original)
            self.check()
        for bundle in gate.BUNDLES:
            stage.preview_records.check_files(self.args.stage / bundle / "Contents/Resources", pins)
        self.assertFalse(Path(str(self.args.stage) + ".a2-calibration-receipt.json").exists())

    def test_v005_requires_active_a2_provider_and_successful_probe_cache_settings(self):
        valid = ("T3K_REQUIRE_A2_PROVIDER:BOOL=ON", "_t3k_a2_api:INTERNAL=1")
        self._set_v005_a2_cache(*valid)
        stage.verify_build_configuration(self.args)

        cases = (
            ("missing provider", ("_t3k_a2_api:INTERNAL=1",), "T3K_REQUIRE_A2_PROVIDER"),
            ("untyped provider", ("T3K_REQUIRE_A2_PROVIDER:UNINITIALIZED=ON", "_t3k_a2_api:INTERNAL=1"),
             "T3K_REQUIRE_A2_PROVIDER"),
            ("duplicate provider", ("T3K_REQUIRE_A2_PROVIDER:BOOL=ON", "T3K_REQUIRE_A2_PROVIDER:BOOL=ON",
                                     "_t3k_a2_api:INTERNAL=1"), "T3K_REQUIRE_A2_PROVIDER"),
            ("missing probe", ("T3K_REQUIRE_A2_PROVIDER:BOOL=ON",), "_t3k_a2_api"),
            ("stale probe", ("T3K_REQUIRE_A2_PROVIDER:BOOL=ON", "_t3k_a2_api:INTERNAL=0"), "_t3k_a2_api"),
            ("untyped probe", ("T3K_REQUIRE_A2_PROVIDER:BOOL=ON", "_t3k_a2_api:STRING=1"), "_t3k_a2_api"),
            ("duplicate probe", ("T3K_REQUIRE_A2_PROVIDER:BOOL=ON", "_t3k_a2_api:INTERNAL=1",
                                  "_t3k_a2_api:INTERNAL=1"), "_t3k_a2_api"),
        )
        for label, settings, expected in cases:
            with self.subTest(case=label):
                self._set_v005_a2_cache(*settings)
                with self.assertRaisesRegex(ValueError, expected):
                    stage.verify_build_configuration(self.args)

    def test_resource_inventory_excludes_unrelated_and_wrong_format_files(self):
        folder = self.records["AU"].parent
        for name in ("unreviewed.bin", "Tone3000Native.AAX.control-shipping.json", "modelnotices-old"):
            path = folder / name
            path.write_bytes(b"unreviewed")
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, "distribution resource"):
                self.check()
            path.unlink()
            self.assertFalse(self.args.stage.exists())
        extra = self.records["AU"].parents[1] / "Old" / "notes.txt"
        extra.parent.mkdir()
        extra.write_text("unrelated")
        with self.assertRaisesRegex(ValueError, "bundle inventory"):
            self.check()
        self.assertFalse(self.args.stage.exists())
        extra.unlink()
        extra.parent.rmdir()
        root_extra = self.records["AU"].parents[2] / "notes.txt"
        root_extra.write_text("unrelated")
        with self.assertRaisesRegex(ValueError, "(bundle root inventory|unexpected link)"):
            self.check()
        self.assertFalse(self.args.stage.exists())

    def test_shipping_report_is_bound_to_governed_executable(self):
        report = self.records["AU"].parent / "Tone3000Native.AUv2.control-shipping-report.json"
        value = stage.read_record(report)
        value.update(artifact="/tmp/unrelated", artifact_size_bytes=1,
                     symbol_scanner="unavailable", dependency_scanner="unavailable",
                     architecture_scanner="unavailable")
        write(report, value)
        self.sync_governed_resource("AU", report.name)
        with self.assertRaisesRegex(ValueError, "(governed executable|generated resource)"):
            self.check()
        self.assertFalse(self.args.stage.exists())

    @unittest.skipUnless(shutil.which("cmake"), "requires cmake shipping checker")
    def test_shipping_checker_recomputes_report_from_exact_executable(self):
        resources = self.records["AU"].parent
        executable = self.records["AU"].parents[1] / "MacOS" / gate.NAME
        checker = self.fixture.root / "real-check-control-shipping.cmake"
        checker.write_text(r'''set(REPORT_JSON [=[{"schema":"dev.pulp.control/shipping-report@1","verdict":"pass","target":"Tone3000Native","format":"AUv2","platform":"darwin","architectures":["arm64"],"profile":"production-stripped","artifact":"@ARTIFACT@","artifact_size_bytes":@SIZE@,"symbol_scanner":"nm","dependency_scanner":"otool","architecture_scanner":"lipo","packaged_dependency_binaries_scanned":1}]=])
file(SIZE "${ARTIFACT}" SIZE)
string(REPLACE "@ARTIFACT@" "${ARTIFACT}" REPORT_JSON "${REPORT_JSON}")
string(REPLACE "@SIZE@" "${SIZE}" REPORT_JSON "${REPORT_JSON}")
file(WRITE "${REPORT}" "${REPORT_JSON}")
''')
        stage.check_shipping_report(resources, "AU", executable, executable, checker)
        checker.write_text(checker.read_text().replace('"nm"', '"stale"'))
        with self.assertRaisesRegex(ValueError, "shipping report differs"):
            stage.check_shipping_report(resources, "AU", executable, executable, checker)

    def test_shipping_manifest_markers_bind_digest(self):
        shipping = self.records["AU"].parent / "Tone3000Native.AUv2.control-shipping.json"
        value = stage.read_record(shipping)
        value["platform"] = "darwin"
        value["capability_count"] = 1
        write(shipping, value)
        self.sync_governed_resource("AU", shipping.name)
        with self.assertRaisesRegex(ValueError, "(markers|generated resource)"):
            self.check()
        self.assertFalse(self.args.stage.exists())

    def test_notice_and_icon_structure_is_required(self):
        notices = self.records["AU"].parent / "ThirdPartyNotices.json"
        value = stage.read_record(notices)
        value["notices"] = []
        write(notices, value)
        self.sync_governed_resource("AU", notices.name)
        with self.assertRaisesRegex(ValueError, "generated resource"):
            self.check()
        self.assertFalse(self.args.stage.exists())
        value["notices"] = [dict(name="Fixture", version="1", license="MIT", source="",
                                  license_text="Fixture notice: MIT.")]
        write(notices, value)
        self.sync_governed_resource("AU", notices.name)
        value["notices"][0]["license_text"] = ""
        write(notices, value)
        self.sync_governed_resource("AU", notices.name)
        with self.assertRaisesRegex(ValueError, "generated resource"):
            self.check()
        self.assertFalse(self.args.stage.exists())
        value["notices"][0]["license_text"] = "Fixture notice: MIT."
        write(notices, value)
        self.sync_governed_resource("AU", notices.name)
        notice_text = notices.with_name("ThirdPartyNotices.txt")
        text_original = notice_text.read_bytes()
        notice_text.write_bytes(text_original[:text_original.index(b"=" * 64) + 65])
        self.sync_governed_resource("AU", notice_text.name)
        with self.assertRaisesRegex(ValueError, "(generated resource|notice JSON/TXT)"):
            self.check()
        self.assertFalse(self.args.stage.exists())
        notice_text.write_bytes(text_original)
        self.sync_governed_resource("AU", notice_text.name)
        value["notices"] = []
        write(notices, value)
        self.sync_governed_resource("AU", notices.name)
        with self.assertRaisesRegex(ValueError, "generated resource"):
            self.check()
        self.assertFalse(self.args.stage.exists())
        value["notices"] = [dict(name="Fixture", version="1", license="MIT", source="",
                                  license_text="Fixture notice: MIT.")]
        write(notices, value)
        self.sync_governed_resource("AU", notices.name)
        icon = self.records["AU"].parent / "AppIcon.icns"
        icon.write_bytes(b"icns" + (12).to_bytes(4, "big") + b"icon")
        self.sync_governed_resource("AU", icon.name)
        with self.assertRaisesRegex(ValueError, "generated resource"):
            self.check()
        self.assertFalse(self.args.stage.exists())
        icon.write_bytes(b"icns" + (16).to_bytes(4, "big") + b"ic10" + (8).to_bytes(4, "big"))
        self.sync_governed_resource("AU", icon.name)
        with self.assertRaisesRegex(ValueError, "generated resource"):
            self.check()
        self.assertFalse(self.args.stage.exists())
        icon.write_bytes(fixture_icon(tag=b"pbad"))
        self.sync_governed_resource("AU", icon.name)
        with self.assertRaisesRegex(ValueError, "generated resource"):
            self.check()
        self.assertFalse(self.args.stage.exists())
        icon.write_bytes(fixture_icns([(b"ic10", fixture_png()[:-12]), (b"ic11", fixture_png())]))
        self.sync_governed_resource("AU", icon.name)
        with self.assertRaisesRegex(ValueError, "generated resource"):
            self.check()
        self.assertFalse(self.args.stage.exists())
        icon.write_bytes(fixture_icns([(b"ic09", fixture_png(size=512)), (b"ic04", fixture_argb(16)),
                                       (b"ic05", fixture_argb(32)), (b"info", plistlib.dumps({}))]))
        self.sync_governed_resource("AU", icon.name)
        self.check()
        shutil.rmtree(self.args.stage)
        icon.write_bytes(fixture_icns([(b"ic09", fixture_png())]))
        self.sync_governed_resource("AU", icon.name)
        with self.assertRaisesRegex(ValueError, "generated resource"):
            self.check()
        self.assertFalse(self.args.stage.exists())
        icon.write_bytes(fixture_icns([(b"ic09", fixture_png(size=512)), (b"ic04", fixture_argb(16)[:-1]),
                                       (b"info", plistlib.dumps({}))]))
        self.sync_governed_resource("AU", icon.name)
        with self.assertRaisesRegex(ValueError, "generated resource"):
            self.check()
        self.assertFalse(self.args.stage.exists())
        icon.write_bytes(fixture_icns([(b"ic09", fixture_png(size=512)), (b"is32", fixture_argb(16)),
                                       (b"info", plistlib.dumps({}))]))
        self.sync_governed_resource("AU", icon.name)
        with self.assertRaisesRegex(ValueError, "generated resource"):
            self.check()
        self.assertFalse(self.args.stage.exists())
        icon.write_bytes(fixture_icon(b"\x00\x00\x00\x00\x00"))
        self.sync_governed_resource("AU", icon.name)
        with self.assertRaisesRegex(ValueError, "generated resource"):
            self.check()
        self.assertFalse(self.args.stage.exists())

    def test_png_chunk_order_and_palette_rules_are_required(self):
        icon = self.records["AU"].parent / "AppIcon.icns"

        def reject(png):
            icon.write_bytes(fixture_icns([(b"ic09", png)]))
            self.sync_governed_resource("AU", icon.name)
            with self.assertRaisesRegex(ValueError, "generated resource"):
                self.check()
            self.assertFalse(self.args.stage.exists())

        valid = fixture_png(size=512)
        reject(reorder_png(valid, (1, 0, 2)))  # IDAT before IHDR
        reject(fixture_png_variant(size=512, before_idat=(png_chunk(b"ABCD", b""),)))
        reject(fixture_png_variant(size=512, color_type=3))  # indexed PNG without PLTE
        reject(fixture_png_variant(size=512, color_type=3,
                                   before_idat=(png_chunk(b"PLTE", b"\x00\x00"),)))
        reject(fixture_png_variant(size=512, color_type=0,
                                   before_idat=(png_chunk(b"PLTE", b"\x00\x00\x00"),)))
        split_idat = fixture_png(size=512)
        chunks = []
        offset = 8
        while offset < len(split_idat):
            length = int.from_bytes(split_idat[offset:offset + 4], "big")
            end = offset + 12 + length
            chunks.append(split_idat[offset:end])
            offset = end
        idat = chunks[1]
        payload = idat[8:-4]
        midpoint = len(payload) // 2
        first = png_chunk(b"IDAT", payload[:midpoint])
        second = png_chunk(b"IDAT", payload[midpoint:])
        reject(split_idat[:8] + chunks[0] + first + png_chunk(b"tEXt", b"a\x00b")
               + second + chunks[2])

    def test_bundle_root_requires_only_a_real_contents_directory(self):
        contents = self.records["AU"].parents[2] / "Contents"
        contents.rename(contents.with_name("Contents.real"))
        contents.symlink_to("Contents.real", target_is_directory=True)
        with self.assertRaisesRegex(ValueError, "(bundle root inventory|unexpected link)"):
            self.check()
        self.assertFalse(self.args.stage.exists())

    def test_enrichment_rejects_unrelated_payload_mutation(self):
        original = stage.write_staged_record
        changed = False

        def mutate(path, data):
            nonlocal changed
            original(path, data)
            if not changed:
                changed = True
                license_path = path.parents[0] / "LICENSE"
                license_path.write_bytes(license_path.read_bytes() + b"changed")

        with patch.object(stage, "write_staged_record", side_effect=mutate), \
                self.assertRaisesRegex(ValueError, "payload changed during enrichment"):
            self.check()
        self.assertFalse(self.args.stage.exists())

    def test_generated_resource_set_is_required(self):
        folder = self.records["AU"].parent
        for fmt, record in self.records.items():
            folder = record.parent
            names = ["Tone3000Native." + ("AUv2" if fmt == "AU" else fmt)
                     + ".control-shipping-report.json", "ThirdPartyNotices.json",
                     "ThirdPartyNotices.txt"]
            if fmt != "AAX":
                names.append("AppIcon.icns")
            for name in names:
                path = folder / name
                original = path.read_bytes()
                path.unlink()
                message = "bundle icon" if name == "AppIcon.icns" else "missing or incomplete control manifest set"
                with self.subTest(fmt=fmt, name=name), self.assertRaisesRegex(ValueError, message):
                    self.check()
                self.assertFalse(self.args.stage.exists())
                path.write_bytes(original)

    def test_generated_resources_match_the_product_and_format(self):
        folder = self.records["AU"].parent
        inspector = folder / "Tone3000Native.inspector-capabilities.json"
        stem = "Tone3000Native.AUv2.control-shipping"
        shipping = folder / (stem + ".json")
        manifest = stage.read_record(shipping)
        report = folder / (stem + "-report.json")
        value = stage.read_record(report)
        for defect in (dict(format="AAX"), dict(platform="linux"), dict(architectures=["x86_64"]),
                       dict(verdict="fail")):
            write(report, {**value, **defect})
            with self.subTest(defect=defect), self.assertRaisesRegex(ValueError, "generated resource"):
                self.check()
            self.assertFalse(self.args.stage.exists())
        write(report, value)
        for defect in (dict(platform="linux"), dict(architectures=["x86_64"])):
            write(shipping, {**manifest, **defect})
            with self.subTest(shipping_defect=defect), self.assertRaisesRegex(ValueError, "generated resource"):
                self.check()
            self.assertFalse(self.args.stage.exists())
        write(shipping, manifest)
        for digest in ("0" * 64, None):
            write(shipping, dict(manifest, control_manifest_sha256=digest))
            with self.subTest(digest=digest), self.assertRaisesRegex(ValueError, "control manifest"):
                self.check()
            self.assertFalse(self.args.stage.exists())
        write(shipping, manifest)
        original = inspector.read_bytes()
        inspector.unlink()
        with self.assertRaisesRegex(ValueError, "(control manifest|generated resource)"):
            self.check()
        inspector.write_bytes(original + b" ")
        with self.assertRaisesRegex(ValueError, "(control manifest|generated resource)"):
            self.check()
        inspector.write_bytes(original)
        self.check()

    def test_catalog_sign_in_requires_a_single_valid_client_id(self):
        item = f"T3K_CATALOG_CLIENT_ID:STRING={self.client}"
        cache = self.cache.read_text()
        for bad in ("", item.partition("=")[0] + "=", item + "/", item + "\n" + item,
                    item.replace(":STRING=", ":UNINITIALIZED=")):
            self.cache.write_text(cache.replace(item, bad))
            with self.subTest(setting=bad), self.assertRaisesRegex(ValueError, "T3K_CATALOG_CLIENT_ID"):
                self.check()
            self.assertFalse(self.args.stage.exists())

    def test_rehearsal_catalog_client_stops_staging_before_sdk_checks(self):
        self.cache.write_text(self.cache.read_text().replace(self.client, REHEARSAL_CLIENT))
        with patch.object(stage, "verify_sdk", wraps=stage.verify_sdk) as verify:
            with self.assertRaisesRegex(ValueError, "catalog rehearsal fixture") as error:
                self.check()
            verify.assert_not_called()
        self.assertNotIn(REHEARSAL_CLIENT, str(error.exception))
        self.assertFalse(self.args.stage.exists())

    def test_rehearsal_executable_rejected_even_with_changed_cache_and_fresh_checksums(self):
        for fmt, record in self.records.items():
            binary = record.parents[1] / "MacOS" / gate.NAME
            original = binary.read_bytes()
            binary.write_bytes(original.replace(self.client.encode(), REHEARSAL_CLIENT.encode()))
            self.pin_executables()
            self.args.stage = self.fixture.root / f"stage-{fmt}"
            with self.subTest(fmt=fmt):
                with self.assertRaisesRegex(ValueError, fmt + ".*catalog rehearsal fixture") as error:
                    self.check()
                self.assertNotIn(REHEARSAL_CLIENT, str(error.exception))
                self.assertNotIn(self.client, str(error.exception))
                self.assertFalse(self.args.stage.exists())
            binary.write_bytes(original)

    def test_catalog_client_must_match_the_governed_executables(self):
        self.cache.write_text(self.cache.read_text().replace(self.client, self.client[1:]))
        with self.assertRaisesRegex(ValueError, "catalog client") as error:
            self.check()
        self.assertNotIn(self.client[1:], str(error.exception))
        self.assertFalse(self.args.stage.exists())

    def test_read_only_build_info_remains_read_only_and_source_is_untouched(self):
        original = self.records["AAX"]
        original.chmod(0o444)
        before = original.read_bytes()
        self.check()
        bundle = next(p for p, fmt in gate.BUNDLES.items() if fmt == "AAX")
        staged = self.args.stage / bundle / "Contents/Resources/pulp-build-info.json"
        self.assertEqual(before, original.read_bytes())
        for path in (original, staged):
            self.assertEqual(path.stat().st_mode & 0o777, 0o444)
        self.assertEqual(stage.read_record(staged)["pulp_sdk"]["archive_sha256"], self.args.sdk_archive_sha256)

    def test_later_bundle_cannot_replace_earlier_executable_or_provider(self):
        original = gate.check_bundle_identity
        for name in (gate.NAME, self.provider.name):
            previous = None

            def inspect(bundle, fmt):
                nonlocal previous
                original(bundle, fmt)
                if fmt == "Standalone":
                    previous = bundle / "Contents/MacOS" / name
                if fmt == "AU":
                    previous.write_bytes(b"replacement")

            with self.subTest(name=name), patch.object(gate, "check_bundle_identity", side_effect=inspect), \
                    self.assertRaisesRegex(ValueError, "payload changed|differs"):
                self.check()
            self.assertFalse(self.args.stage.exists())

    def test_alternate_product_configs_fail(self):
        cache = self.cache.read_text()
        for name in ("T3K_MACOS_AUV3", "T3K_PROCESSOR_ONLY", "T3K_FORMAT_TEST_ONLY"):
            self.cache.write_text(cache.replace(name + ":BOOL=OFF", name + ":BOOL=ON"))
            with self.subTest(setting=name), self.assertRaisesRegex(ValueError, name):
                self.check()

    def test_invalid_au_registration_is_refused(self):
        path = self.records["AU"].parents[1] / "Info.plist"
        info = plistlib.loads(path.read_bytes())
        unit, = info["AudioComponents"]
        for fields in ({"AudioComponents-macos": []}, {"AudioComponents": [unit, unit]},
                       {"AudioComponents": [dict(unit, factoryFunction="Unavailable")]},
                       {"AudioComponents": [dict(unit, sandboxSafe=1)]}, {"AudioComponents": [dict(unit, version=4.0)]}):
            path.write_bytes(plistlib.dumps({**info, **fields}))
            with self.subTest(fields=fields), self.assertRaisesRegex(ValueError, "AUv2 registration"):
                self.check()
            self.assertFalse(self.args.stage.exists())

    def test_au_registration_tracks_explicit_release_version(self):
        bundle = self.records["AU"].parents[2]
        path = bundle / "Contents/Info.plist"
        info = plistlib.loads(path.read_bytes())
        info["AudioComponents"][0]["version"] = 5
        path.write_bytes(plistlib.dumps(info))
        with self.assertRaisesRegex(ValueError, "AUv2 registration"):
            stage.check_au_registration(bundle)
        stage.check_au_registration(bundle, release_version="0.0.5")
        info["AudioComponents"][0]["version"] = 1 * 65536 + 2 * 256 + 3
        path.write_bytes(plistlib.dumps(info))
        stage.check_au_registration(bundle, release_version="1.2.3")

    def test_explicit_release_version_stages_matching_auv2_registration(self):
        self.args.release_version = "0.0.5"
        self.cache.write_text(self.cache.read_text().replace(
            "T3K_BUILD_VERSION:STRING=0.0.4", "T3K_BUILD_VERSION:STRING=0.0.5"))
        with self.cache.open("a") as cache:
            cache.write("T3K_REQUIRE_A2_PROVIDER:BOOL=ON\n_t3k_a2_api:INTERNAL=1\n")
        for record in self.records.values():
            info = stage.read_record(record)
            info["product"]["version"] = "0.0.5"
            write(record, info)
        for relative, fmt in gate.BUNDLES.items():
            bundle = (self.args.build if fmt == "Standalone" else self.args.build / fmt) / relative.name
            path = bundle / "Contents/Info.plist"
            info = plistlib.loads(path.read_bytes())
            info["CFBundleVersion"] = info["CFBundleShortVersionString"] = "0.0.5"
            if gate.BUNDLES[relative] == "AU":
                info["AudioComponents"][0]["version"] = 5
            path.write_bytes(plistlib.dumps(info))
        with self.assertRaisesRegex(ValueError, "approved SDK pin for installer 0.0.5"):
            self.check()
        self.assertFalse(self.args.stage.exists())
        with self.fixture.successor_sdk_approval():
            self.check()
        self.assertEqual(
            stage.read_record(self.args.stage / next(path for path, fmt in gate.BUNDLES.items()
                                                     if fmt == "AU")
                              / "Contents/Resources/pulp-build-info.json")["product"]["version"],
            "0.0.5")

    def test_required_distribution_material_must_match_source(self):
        self.assertEqual(len(stage.DISTRIBUTION_RESOURCES), 15)
        for name in ("LICENSE", "upstream-source.json", "ModelNotices/NAM-A2-Notice.txt"):
            target = self.records["CLAP"].parent / name
            original = target.read_bytes()
            target.unlink()
            with self.subTest(missing=name), self.assertRaisesRegex(ValueError, "distribution resource"):
                self.check()
            target.write_bytes(b"stale")
            with self.subTest(stale=name), self.assertRaisesRegex(ValueError, "distribution resource"):
                self.check()
            target.write_bytes(original)
            self.assertFalse(self.args.stage.exists())

    def test_late_destination_is_not_replaced(self):
        source = self.fixture.root / "scratch"
        source.mkdir()
        self.args.stage.mkdir()
        before = self.args.stage.stat().st_ino
        with self.assertRaises(FileExistsError):
            stage.publish_stage(source.resolve(), self.args.stage.resolve())
        self.assertTrue(source.exists())
        self.assertEqual(self.args.stage.stat().st_ino, before)

    def test_special_files_and_unshippable_modes_are_rejected(self):
        file = self.records["Standalone"].parent / "bad"
        os.mkfifo(file)
        with self.assertRaisesRegex(ValueError, "regular file"):
            self.check()
        file.unlink()
        file.write_bytes(b"test")
        file.chmod(0o666)
        with self.assertRaisesRegex(ValueError, "unsupported build mode"):
            self.check()
        self.assertFalse(self.args.stage.exists())

    def test_empty_directories_only_allowed_for_the_aax_factory_presets(self):
        self.assertTrue((self.records["AAX"].parents[1] / "Factory Presets").is_dir())
        extra = self.records["AU"].parents[1] / "Factory Presets"
        extra.mkdir()
        with self.assertRaisesRegex(ValueError, "unexpected empty directory"):
            self.check()
        self.assertFalse(self.args.stage.exists())
        extra.rmdir()
        self.check()

    def test_mutating_a_checked_executable_during_signature_inspection_fails(self):
        def mutate(path):
            if path.name == gate.NAME:
                path.write_bytes(path.read_bytes() + b"changed")
        with self.assertRaisesRegex(ValueError, "payload changed during signature checks"):
            self.check(inspect=mutate)
        self.assertFalse(self.args.stage.exists())

    def test_source_change_during_copy_is_detected(self):
        # The AU bundle is the app directory containing Contents/. Mutate it
        # after its copy returns so the source-side identity comparison proves
        # the staging TOCTOU guard rather than a preflight check.
        source = self.records["AU"].parents[2]
        original_copytree = stage.shutil.copytree

        def mutate(*args, **kwargs):
            result = original_copytree(*args, **kwargs)
            if Path(args[0]).samefile(source):
                path = source / "Contents/Resources/pulp-build-info.json"
                path.write_bytes(path.read_bytes() + b"changed")
            return result

        with patch.object(stage.shutil, "copytree", side_effect=mutate), \
                self.assertRaisesRegex(ValueError, "source bundle changed during staging"):
            self.check()
        self.assertFalse(self.args.stage.exists())

    def test_payload_change_during_packaging_is_detected(self):
        with patch.object(stage, "preflight_bom", side_effect=lambda root: (root / "unexpected").touch()), \
                self.assertRaisesRegex(ValueError, "payload changed"):
            self.check()
        self.assertFalse(self.args.stage.exists())

    def test_unsigned_executable_swap_cannot_use_earlier_checksums(self):
        path = self.records["AAX"].parents[1] / "MacOS" / gate.NAME
        path.write_bytes(path.read_bytes() + b"changed")
        with self.assertRaisesRegex(ValueError, "AAX.*governed build"):
            self.check()
        self.assertFalse(self.args.stage.exists())

    def test_checksum_receipt_requires_trusted_digest_and_exactly_five_paths(self):
        record = self.args.build_checksums
        original = record.read_text()
        record.write_text(original + "extra\n")
        with self.assertRaisesRegex(ValueError, "governed build receipt digest"):
            self.check()
        for case, lines in (("missing", original.splitlines()[:4]),
                            ("duplicate", original.splitlines() + original.splitlines()[:1]),
                            ("renamed", original.replace("AU/", "OLD/").splitlines())):
            record.write_text("\n".join(lines) + "\n")
            self.args.build_checksums_sha256 = hashlib.sha256(record.read_bytes()).hexdigest()
            with self.subTest(case=case), self.assertRaisesRegex(ValueError, "governed build receipt"):
                self.check()
            self.assertFalse(self.args.stage.exists())

    def test_stale_sources_or_build_configuration(self):
        self.dirty = True
        with self.assertRaisesRegex(ValueError, "clean"):
            self.check()
        self.dirty = False
        self.tag = "0" * 40
        with self.assertRaisesRegex(ValueError, "release tag"):
            self.check()
        self.tag = self.args.pulp
        self.cache.write_text(self.cache.read_text().replace("AAX_PREVIEW:BOOL=ON", "AAX_PREVIEW:BOOL=OFF"))
        with self.assertRaisesRegex(ValueError, "T3K_AAX_PREVIEW"):
            self.check()

    def test_rechecks_sdk_eligibility_before_staging(self):
        marker = stage.read_record(self.marker)
        marker["distribution_eligible"] = False
        write(self.marker, marker)
        self.pack_sdk()
        with self.assertRaisesRegex(ValueError, "official release SDK"):
            self.check()
        self.assertFalse(self.args.stage.exists())

    def test_staging_rejects_stale_gpu_stamps_even_with_diagnostic_attribute(self):
        self.args.diagnostic_only = True
        for source, dawn, symbol in (("3" * 40, self.dawn, stamps.SOURCE_SYMBOL),
                                     (self.args.pulp, "4" * 40, stamps.DAWN_SYMBOL)):
            self.setup_stamps(self.archive, source, dawn)
            self.pack_sdk()
            with self.subTest(symbol=symbol), \
                    patch.object(stage.shutil, "copytree", side_effect=AssertionError("premature bundle copy")), \
                    self.assertRaisesRegex(stamps.VerificationError, symbol):
                self.check()
            self.assertFalse(os.path.lexists(self.args.stage))

    def test_staging_cannot_select_a_historical_diagnostic_pin(self):
        self.args.diagnostic_only = True
        historical = gate.APPROVED_SDK
        with patch.object(gate, "DIAGNOSTIC_SDKS", frozenset({historical})), \
                patch.object(gate, "APPROVED_SDK", None), self.assertRaisesRegex(ValueError, "approved SDK"):
            self.check()
        self.apple_calls.assert_not_called()
        self.assertFalse(os.path.lexists(self.args.stage))

    def test_output_cannot_be_inside_an_input(self):
        for folder in (self.args.sdk_prefix, self.args.pulp_source, self.records["AU"].parent):
            self.args.stage = folder / "bad-stage"
            with self.subTest(folder=folder), self.assertRaisesRegex(ValueError, "input tree"):
                self.check()

    def test_output_cannot_dirty_tone_source_or_build_root(self):
        source = self.fixture.root / "checkout"
        source.mkdir()
        self.cache.write_text(self.cache.read_text().replace(str(stage.SOURCE), str(source)))
        alias = self.fixture.root / "linked-checkout"
        alias.symlink_to(source, target_is_directory=True)
        with patch.object(stage, "SOURCE", source):
            folders = [source, alias, self.args.build]
            if (source.parent / "CHECKOUT").exists():
                folders.append(source.parent / "CHECKOUT")
            for index, folder in enumerate(folders):
                self.args.stage = folder / f"stage{index}"
                with self.subTest(folder=folder), self.assertRaisesRegex(ValueError, "input tree"):
                    self.check()
                self.assertFalse(self.args.stage.exists())

    def test_signed_provider_under_an_unsigned_bundle_fails_staging(self):
        def inspect(code):
            signed = code.name == self.provider.name
            result = subprocess.CompletedProcess([], 0, stderr="Authority=Developer ID Application: Example"
                                                 if signed else "Signature=adhoc")
            with patch.object(subprocess, "run", return_value=result):
                check(code)

        check = stage.check_unsigned
        with self.assertRaisesRegex(ValueError, "before PACE"):
            self.check(inspect)
        self.assertFalse(self.args.stage.exists())

    def test_unlisted_nested_code_cannot_be_staged(self):
        resources = self.records["AU"].parent
        for index, (name, content, mode) in enumerate((
                ("data", fixtures.provider_bytes(), 0o644),
                ("arm-helper", b"\xca\xfe\xba\xbe" + b"fat-image", 0o644),
                ("script", b"#!/bin/sh\nexit 0", 0o755))):
            path = resources / name
            path.write_bytes(content)
            path.chmod(mode)
            self.args.stage = self.fixture.root / f"stage{index}"
            try:
                with self.subTest(path=path), self.assertRaisesRegex(ValueError, "unexpected nested code"):
                    self.check()
            finally:
                path.unlink()
            self.assertFalse(self.args.stage.exists())

    def test_provider_must_be_the_actual_sdk_binary(self):
        provider = self.records["AU"].parents[1] / "MacOS" / self.provider.name
        provider.write_bytes(b"stale provider")
        with self.assertRaisesRegex(ValueError, "provider differs"):
            self.check()
        provider.unlink()
        with self.assertRaisesRegex(ValueError, "one declared Vellum provider"):
            self.check()

    def test_pre_signing_sdk_must_match_vellum_including_original_signature_bytes(self):
        self.provider.write_bytes(fixtures.provider_bytes(signature=b"changed signature"))
        for record in self.records.values():
            shutil.copyfile(self.provider, record.parents[1] / "MacOS" / self.provider.name)
        self.pack_sdk()
        with self.assertRaisesRegex(ValueError, "Pulp SDK provider differs from Vellum archive"):
            self.check()
        self.assertFalse(self.args.stage.exists())

    def test_unapproved_release_never_creates_a_stage(self):
        self.args.pulp = "7" * 40
        with self.assertRaisesRegex(ValueError, "approved SDK"):
            self.check()
        self.assertFalse(os.path.lexists(self.args.stage))

    def test_last_rejected_bundle_leaves_no_staging_directory(self):
        record = self.records["AAX"]
        original = record.read_bytes()
        for section, key, value in (("pulp_sdk", "archive_sha256", "9" * 64),
                                    ("pulp_sdk", "provenance_kind", "source-install"),
                                    ("product", "source_git_dirty", True), ("runtime_pins", "extra", True)):
            with self.subTest(section=section, key=key):
                info = json.loads(original)
                info[section][key] = value
                write(record, info)
                with self.assertRaisesRegex(ValueError, "provenance|runtime pins"):
                    self.check()
                self.assertFalse(self.args.stage.exists())

    def test_build_provenance_requires_arm64_macos_target(self):
        record = self.records["AAX"]
        original = record.read_bytes()
        for section, key, value in (("product", "target", "OtherTarget"),
                                    ("build", "archs", ["x86_64"]),
                                    ("build", "archs", "arm64"),
                                    ("build", "min_os", {"platform": "ios"}),
                                    ("build", "min_os", None)):
            info = json.loads(original)
            if value is None:
                del info[section][key]
            else:
                info[section][key] = value
            write(record, info)
            with self.subTest(section=section, key=key, value=value), \
                    self.assertRaisesRegex(ValueError, "provenance"):
                self.check()
            self.assertFalse(self.args.stage.exists())
        write(record, json.loads(original))

    def test_appledouble_links_and_markers_are_rejected(self):
        root = self.records["AU"].parent
        for name, error in (("._metadata", "AppleDouble"), ("alias", "link"), ("dev.dylib", "forbidden marker")):
            with self.subTest(name=name):
                path = root / name
                if name == "alias":
                    path.symlink_to(self.marker)
                else:
                    path.write_bytes(b"PULP_TEST_POINTER_DRAG")
                with self.assertRaisesRegex(ValueError, error):
                    self.check()
                path.unlink()

    def test_unsigned_payload_rejects_stale_pace_entries(self):
        for fmt, entry in (("AAX", "codesign.dsig"), ("AAX", "__Pace_Eden.bundle"),
                           ("AU", "SIGNATURES"), ("VST3", "__pace_eden")):
            target = self.records[fmt].parent / entry
            target.write_bytes(b"stale signature")
            with self.subTest(entry=entry), self.assertRaisesRegex(ValueError, "PACE"):
                self.check()
            target.unlink()
            self.assertFalse(self.args.stage.exists())

    def test_serialized_record_cannot_introduce_a_marker(self):
        path = self.records["AAX"]
        encoded = json.dumps(dict(stage.read_record(path), note="PULP_TEST_POINTER_DRAG"))
        path.write_text(encoded.replace("DRAG", r"DR\u0041G"))
        self.assertIsNone(gate.FORBIDDEN.search(path.read_bytes()))
        with self.assertRaisesRegex(ValueError, "forbidden marker"):
            self.check()
        self.assertFalse(self.args.stage.exists())

    def test_developer_signed_and_unrecognized_inputs_are_rejected(self):
        for code, detail, ok in ((0, "Signature=adhoc", True), (1, "code object is not signed at all", True),
                                 (0, "Authority=Developer ID Application: Example", False),
                                 (1, "bundle format unrecognized", False)):
            result = subprocess.CompletedProcess([], code, stderr=detail)
            with self.subTest(detail=detail), patch.object(subprocess, "run", return_value=result):
                if ok:
                    stage.check_unsigned(self.args.build)
                else:
                    with self.assertRaisesRegex(ValueError, "before PACE"):
                        stage.check_unsigned(self.args.build)


if __name__ == "__main__":
    unittest.main()
