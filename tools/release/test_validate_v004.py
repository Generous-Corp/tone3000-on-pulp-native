"""Synthetic parser tests only. No host, signing or release evidence."""
import hashlib
import io
import json
import os
import plistlib
import shutil
import stat
import struct
import subprocess
import sys
import tarfile
import tempfile
import unittest
import xml.etree.ElementTree as ET
from contextlib import redirect_stderr, redirect_stdout
from functools import partial, partialmethod
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch
from urllib.parse import quote, unquote

import validate_v004 as gate
import preview_records
from test_a2_measured_timing import FULL, LITE, MODEL, OS_BUILD, _fail, _manifest, _json
from a2_measured_timing import measured_header, timing_link_blob
import a2_measured_timing
import stage_a2_calibration
from test_stage_a2_timing import arm64_macho
from stage_a2_timing import timing_identity


PROVIDER = "libvellum-skia-dawn-provider-aabbccddeeff.dylib"


def provider_bytes(content=b"pinned SDK bytes", signature=b"test signature", extra_sizes=()):
    """Small arm64 Mach-O layout fixture. Signature verification is mocked separately."""
    extra = b"".join(struct.pack("<II", 0x1b, n) + bytes(n - 8) for n in extra_sizes)
    fileoff = 120 + len(extra)
    header = struct.pack("<8I", 0xfeedfacf, 0x0100000c, 0, 6, 2 + len(extra_sizes), 88 + len(extra), 0, 0)
    linkedit = struct.pack("<II16s4Q4I", 0x19, 72, b"__LINKEDIT", 0, 16384,
                           fileoff, len(content) + len(signature), 1, 1, 0, 0)
    code_signature = struct.pack("<4I", 0x1d, 16, fileoff + len(content), len(signature))
    return header + extra + linkedit + code_signature + content + signature


A2_ON_CPU = gate.A2_ON_CPU  # as shipped, before any test changes it


class ReleaseGuidance(unittest.TestCase):
    def test_macos_and_aax_examples_use_the_approved_sdk(self):
        readme = (Path(__file__).resolve().parents[2] / "README.md").read_text()
        macos, aax = readme.split("### Build and install with AAX")
        sdk = gate.APPROVED_SDK
        link = (f"[Pulp v{sdk.sdk} macOS arm64 SDK]"
                f"(https://github.com/Generous-Corp/pulp/releases/tag/v{sdk.sdk})")
        self.assertIn("[official SDK release contract](tools/release/README.md#release-validation)", macos)
        self.assertIn(f"{link}, which includes Vellum v{sdk.vellum_version}.", macos)
        self.assertIn(link, aax.split("### Install a published macOS release")[0])

    def test_readmes_track_held_sdks(self):
        docs = Path(__file__).resolve().parent
        self.assertIn("](tools/release/README.md)", (docs.parents[1] / "README.md").read_text())
        paragraphs = (docs / "README.md").read_text().split("\n\n")
        listed = paragraphs[paragraphs.index("**Held Pulp SDK versions**") + 1]
        self.assertEqual(set(listed.split(", ")), gate.HELD_SDK_VERSIONS)
        checklist = (docs.parents[1] / "docs/release-v0.0.4-checklist.md").read_text()
        self.assertIn("](../tools/release/README.md)", checklist)

    def test_historical_archives_are_explicitly_blocked(self):
        self.assertNotIn(gate.APPROVED_SDK, gate.DIAGNOSTIC_SDKS)
        self.assertIn("1.319.0", gate.HELD_SDK_VERSIONS)
        self.assertIn("1.320.0", gate.HELD_SDK_VERSIONS)
        self.assertIn("345f6f49787806f93ee887b339220e9322266afdf10b85db0eda626fcca10fac",
                      gate.HELD_SDK_ARCHIVE_SHA256)
        self.assertIn("fed648cea434423c072c1001e3a9b9f7bb7e38090e9ddc46fe4007a3ad9ec9a5",
                      gate.HELD_SDK_ARCHIVE_SHA256)

    def test_sdk_comparison_names_the_member_inside_the_ci_zip(self):
        docs = Path(__file__).resolve().parent
        readme = (docs / "README.md").read_text()
        self.assertIn("tarball inside [CI artifact 17909894270]", readme)
        receipt = (docs.parents[1] / "docs/release-evidence/pulp-1.314.0-arm64.md").read_text()
        tarball = "e299ed1b8829f69ea34f3f18d14bd980b9c23766cda57e0ee2626822092c5ad9"
        archive = "77a806c92814960de02028c4baf679f8df19589683eda8af16090e99bcd64f44"
        self.assertEqual(receipt.count(f"{tarball}  pulp-sdk-darwin-arm64.tar.gz"), 2)
        self.assertIn(f"{archive}  sdk-17909894270.zip", receipt)
        self.assertIn(tarball, gate.HELD_SDK_ARCHIVE_SHA256)


class ReleasePinChecks(unittest.TestCase):
    def setUp(self):
        self.args = SimpleNamespace(source="1" * 40, sdk="9.9.9", pulp="2" * 40,
                                    sdk_archive_sha256="3" * 64, vellum_version="0.2.13",
                                    vellum_archive_sha256="4" * 64)

    def test_a2_policy_is_version_specific(self):
        self.assertIs(gate.A2_ON_CPU, True)
        self.assertIs(gate.a2_on_cpu_for_version("0.0.4"), True)
        self.assertIs(gate.a2_on_cpu_for_version("0.0.5"), False)
        with self.assertRaisesRegex(ValueError, "unsupported installer release version"):
            gate.a2_on_cpu_for_version("0.0.6")

    def test_v005_requires_exact_official_inputs_in_both_modes(self):
        expected = gate.ReleaseSDK(
            "1.333.0", "ea830d94af0ac49c5d88d86804153b318785a8be",
            "0727fa699459c67834e62dc4644e01f1c6a196af6c943f77989f1987258dedb2",
            "0.2.16", "446ed864392c89651d533dcb76edd68bfee3b1ae9480d417003b9f45104de242")
        self.assertEqual(gate.APPROVED_SDK_V005, expected)
        args = SimpleNamespace(source=self.args.source, release_version="0.0.5", **expected._asdict())
        for release in (False, True):
            gate.verify_archive_pins(args, release=release)
            for field, value in (
                ("sdk", "1.332.0"),
                ("pulp", "4d070ade1d352c016be08ec62a8dcc372606e658"),  # Tag object
                ("sdk_archive_sha256", "80fcd6f4b70d02e7b37c552ec72ec3a49ec6692ffd44c4c9828bf55eb0233735"),  # CI ZIP
                ("vellum_version", "0.2.15"),
                ("vellum_archive_sha256", "c18815a8f805e71d159b5ad53323f60aef4f350a88855578609e3d358e685a7f"),  # Manifest
            ):
                changed = SimpleNamespace(**{**vars(args), field: value})
                with self.subTest(field=field, release=release), self.assertRaisesRegex(ValueError, "approved SDK"):
                    gate.verify_archive_pins(changed, release=release)
            with patch.object(gate, "APPROVED_SDK_V005", None), self.assertRaisesRegex(ValueError, "approved SDK"):
                gate.verify_archive_pins(args, release=release)

    def test_v005_has_no_historical_fallback(self):
        for pin in (gate.APPROVED_SDK, *gate.DIAGNOSTIC_SDKS):
            args = SimpleNamespace(source=self.args.source, release_version="0.0.5", **pin._asdict())
            for release in (False, True):
                with self.subTest(sdk=pin.sdk, release=release), self.assertRaisesRegex(
                        ValueError, "held Pulp SDK|approved SDK pin for installer 0.0.5"):
                    gate.verify_archive_pins(args, release=release)

    def test_sdk_approvals_are_independent_in_both_modes(self):
        successor = gate.ReleaseSDK("9.9.9", "2" * 40, "3" * 64, "0.2.13", "4" * 64)
        with patch.object(gate, "APPROVED_SDK_V005", successor):
            for version, pin, other in (("0.0.4", gate.APPROVED_SDK, successor),
                                        ("0.0.5", successor, gate.APPROVED_SDK)):
                args = SimpleNamespace(source=self.args.source, release_version=version, **pin._asdict())
                wrong = SimpleNamespace(source=self.args.source, release_version=version, **other._asdict())
                for release in (False, True):
                    with self.subTest(version=version, release=release):
                        gate.verify_archive_pins(args, release=release)
                        with self.assertRaisesRegex(ValueError, "approved SDK pin"):
                            gate.verify_archive_pins(wrong, release=release)

    def test_only_published_arm64_sdk_and_locked_vellum_match(self):
        args = SimpleNamespace(source=self.args.source, sdk="1.319.0",
                               pulp="e3d16c0cebd363d1f00bffdcb79ac0c023924c36",
                               sdk_archive_sha256="345f6f49787806f93ee887b339220e9322266afdf10b85db0eda626fcca10fac",
                               vellum_version="0.2.13",
                               vellum_archive_sha256="9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98")
        with self.assertRaisesRegex(ValueError, "held Pulp SDK"):
            gate.verify_archive_pins(args)
        gate.verify_archive_pins(args, release=False)

        expected = gate.ReleaseSDK(
            "1.321.0", "235132f6f963a7aed8a2f1f8505a7eb780dca90f",
            "6a31b32f0846da7576731eba28e23fc060f18947820a7c9f9c9bc90d0f457624",
            "0.2.13", "9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98")
        self.assertEqual(gate.APPROVED_SDK, expected)
        args = SimpleNamespace(source=self.args.source, **expected._asdict())
        for release in (True, False):
            gate.verify_archive_pins(args, release=release)
            for field, value in (
                ("sdk", "1.321.1"),
                ("pulp", "38700d1ee66eaea2cb483c7a79b034e94f4a33b4"),  # Annotated tag object
                ("sdk_archive_sha256", "988b344217172e17dd9a079d639489471544353f15f7c41c0d7c07d2bee94c8c"),  # CI ZIP
                ("sdk_archive_sha256", "8f899d4df77bf684b1cd0924e3963d40de69b62fb28e596af34099b7c21f11eb"),  # CLI
                ("vellum_version", "0.2.14"),
                ("vellum_archive_sha256", "79860fa1d7b0374f761690a20fd4faad02076189cec6d501306adaafa72dc788"),  # Manifest
            ):
                changed = SimpleNamespace(**{**vars(args), field: value})
                with self.subTest(field=field, value=value, release=release), self.assertRaisesRegex(ValueError, "approved SDK"):
                    gate.verify_archive_pins(changed, release=release)

    def test_patch_release_requires_only_the_independently_approved_exact_pin(self):
        # Use a synthetic patch version for this isolated comparison.
        pin = gate.ReleaseSDK("1.320.1", "2" * 40, "3" * 64, "0.2.13", "4" * 64)
        args = SimpleNamespace(source=self.args.source, **pin._asdict())
        with self.assertRaises(ValueError):
            gate.verify_archive_pins(args)
        with patch.object(gate, "APPROVED_SDK", pin):
            gate.verify_archive_pins(args)
            for diagnostic in gate.DIAGNOSTIC_SDKS:
                args.sdk_archive_sha256 = diagnostic.sdk_archive_sha256
                with self.assertRaisesRegex(ValueError, "held Pulp SDK archive"):
                    gate.verify_archive_pins(args)

    def test_arbitrary_well_formed_pins_do_not_authorize_a_release(self):
        with self.assertRaisesRegex(ValueError, "approved SDK"):
            gate.verify_archive_pins(self.args)

    def test_diagnostic_mode_accepts_a_historic_input_without_release_authority(self):
        args = SimpleNamespace(source=self.args.source, sdk="1.320.0",
                               pulp="b8de4643622ad3793816bb6632b8b08e51c69f89",
                               sdk_archive_sha256="fed648cea434423c072c1001e3a9b9f7bb7e38090e9ddc46fe4007a3ad9ec9a5",
                               vellum_version="0.2.13",
                               vellum_archive_sha256="9a2816e76281687a830b39cf7e9b9bd8a585ea642b4aef70549f01b63054cd98")
        gate.verify_archive_pins(args, release=False)
        with self.assertRaisesRegex(ValueError, "held Pulp SDK"):
            gate.verify_archive_pins(args)
        for key in ("sdk", "pulp", "sdk_archive_sha256", "vellum_version", "vellum_archive_sha256"):
            value = "0.2.14" if key == "vellum_version" else getattr(self.args, key)
            changed = SimpleNamespace(**{**vars(args), key: value})
            with self.subTest(key=key), self.assertRaises(ValueError):
                gate.verify_archive_pins(changed, release=False)
        with self.assertRaises(ValueError):
            gate.verify_archive_pins(self.args, release=False)

    def test_each_approved_release_field_is_required(self):
        approved = gate.ReleaseSDK("9.9.9", "2" * 40, "3" * 64, "0.2.13", "4" * 64)
        with patch.object(gate, "APPROVED_SDK", None), self.assertRaisesRegex(ValueError, "approved SDK"):
            gate.verify_archive_pins(self.args)
        with patch.object(gate, "APPROVED_SDK", approved):
            gate.verify_archive_pins(self.args)
            for key, value in (("sdk", "9.9.8"), ("pulp", "5" * 40), ("sdk_archive_sha256", "6" * 64),
                               ("vellum_version", "0.2.14"), ("vellum_archive_sha256", "7" * 64)):
                changed = SimpleNamespace(**{**vars(self.args), key: value})
                with self.subTest(key=key), self.assertRaisesRegex(ValueError, "approved SDK"):
                    gate.verify_archive_pins(changed)


def calibration_targets(*targets):
    """Build complete inputs before pinning, optionally failing one original cell per target."""
    records = {}
    timing = {"lead_blocks": 5, "records": []}
    for model, build, failed_tier in targets:
        originals, manifest = _manifest()
        for item in manifest["records"]:
            record = json.loads(originals[item["filename"]])
            tier = record["model"]["kind"]
            record["machine"].update(hardware_model=model, macos_build=build)
            if tier == failed_tier:
                # Exercise both a one-stream baseline and a four-stream cell.
                _fail(record["cells"][7 if tier == "lite" else 5], invalid=1)
            item["filename"] = f"{model}-{build}-{tier}.json"
            records[item["filename"]] = _json(record)
            timing["records"].append(item)
    return records, timing


# Each is a GPU that is not the reviewed Apple M5 Max (0x106B, 0).
WRONG_M5_GPUS = (dict(name="Apple M3 Ultra"), dict(vendor_id=0x10DE), dict(device_id=1, native_device_id=1))


def wrong_gpu_targets(**gpu):
    """Reviewed M5 names and machine fields whose records carry another GPU identity."""
    records, timing = calibration_targets(("Mac17,7", "26C62", None))
    for name, raw in list(records.items()):
        record = json.loads(raw)
        record["gpu"].update(gpu)
        records[name] = _json(record)
    return records, timing


def unchecked_gpu_identity():
    """Build evidence as an attacker would: with the reviewed-GPU check lifted. Checks run unlifted."""
    return patch.dict(a2_measured_timing.REVIEWED_TARGET_GPUS, clear=True)


def calibrated_fixture(root, args, provider, dawn, *, pulp=None, record_dawn=None, inputs=None):
    """Produce synthetic Lite and Full records and their compiled identity for isolated tests."""
    root.mkdir(exist_ok=True)
    records, timing = inputs or _manifest()
    timing.update(sdk_version=args.sdk, provider_build=provider)
    pins = {}
    for item in timing["records"]:
        name = item["filename"]
        record = json.loads(records[name])
        record["sdk"].update(revision=pulp or args.pulp, dawn_revision=record_dawn or dawn)
        records[name] = _json(record)
        item["sha256"] = pins[name] = hashlib.sha256(records[name]).hexdigest()
    calibration = dict(sdk_version=args.sdk, provider_build=provider,
                       records=[dict(filename=name, sha256=pin) for name, pin in sorted(pins.items())])
    args.a2_calibration_provider_build = provider
    args.a2_calibration_manifest = root / "approvals.json"
    args.a2_calibration_manifest.write_bytes(_json(calibration))
    args.a2_calibration_manifest_sha256 = hashlib.sha256(_json(calibration)).hexdigest()
    args.a2_timing_manifest = root / "timing.json"
    args.a2_timing_manifest.write_bytes(_json(timing))
    args.a2_timing_manifest_sha256 = hashlib.sha256(_json(timing)).hexdigest()
    table = measured_header(_json(timing), pins, records, args.sdk, provider)
    marker = timing_identity(args.a2_calibration_manifest_sha256, args.a2_timing_manifest_sha256, table)
    return records, timing_link_blob(_json(timing), records, args.sdk, provider,
                                     args.a2_calibration_manifest_sha256,
                                     args.a2_timing_manifest_sha256, marker)


def withdrawn_timing_cases(root, args):
    # Keep the approvals out of the invocation and the records out of the bundles.
    _, linked = calibrated_fixture(root.resolve() / "withdrawn", SimpleNamespace(**vars(args)),
                                   "provider-1", "6b" * 20)
    legacy = timing_identity("a" * 64, "b" * 64, b"old table") + b"\0"
    # The full linked section itself includes a legacy literal. Also exercise
    # the section name alone so a literal-only scanner cannot pass.
    return (("AAX", linked, b""), ("CLAP", b"\0", b""), ("AU", None, legacy))


class CalibrationFixture:
    """Populate synthetic products and pin the corresponding staging receipt."""

    def prepare_calibration(self, bundles, inputs=None):
        self.dawn = "6b" * 20
        self.records, linked = calibrated_fixture(self.root.resolve(), self.args, "provider-1", self.dawn,
                                                  inputs=inputs)
        for fmt, bundle in bundles.items():
            resources = bundle / "Contents/Resources/A2Calibration"
            resources.mkdir(parents=True)
            for name, data in self.records.items():
                (resources / name).write_bytes(data)
            info = resources.parent / "pulp-build-info.json"
            record = json.loads(info.read_bytes()) if info.exists() else {"runtime_pins": {}}
            record["runtime_pins"]["dawn"] = {"commit": self.dawn}
            info.write_bytes(_json(record))
            binary = bundle / "Contents/MacOS" / gate.NAME
            binary.parent.mkdir(exist_ok=True)
            image = bytearray(arm64_macho(linked))
            if fmt == "Standalone":
                struct.pack_into("<I", image, 12, 2)  # MH_EXECUTE instead of MH_BUNDLE
            binary.write_bytes(image)

    def receipt_bytes(self, *, formats=None):
        inputs = json.loads(self.args.a2_calibration_manifest.read_bytes())["records"]
        formats = formats or [
            {"format": fmt, "resource_path": str(path / "Contents/Resources/A2Calibration"),
             "records": [dict(item, size_bytes=len(self.records[item["filename"]])) for item in inputs]}
            for path, fmt in gate.BUNDLES.items()
        ]
        return (json.dumps({
            "schema": gate.A2_CALIBRATION_RECEIPT_SCHEMA,
            "sdk_version": self.args.sdk, "provider_build": self.args.a2_calibration_provider_build,
            "manifest_name": self.args.a2_calibration_manifest.name,
            "manifest_sha256": self.args.a2_calibration_manifest_sha256,
            "timing_manifest_sha256": self.args.a2_timing_manifest_sha256, "dawn_revision": self.dawn,
            "source_commit": self.args.source, "pulp_commit": self.args.pulp,
            "vellum_version": self.args.vellum_version, "sdk_archive_sha256": self.args.sdk_archive_sha256,
            "vellum_archive_sha256": self.args.vellum_archive_sha256,
            "interpretation": gate.A2_CALIBRATION_INTERPRETATION,
            "records": inputs, "formats": formats,
        }, sort_keys=True, indent=2) + "\n").encode()

    def write_receipt(self, data=None):
        data = self.receipt_bytes() if data is None else data
        path = self.root.resolve() / "staging-receipt.json"
        path.write_bytes(data)
        self.args.a2_calibration_receipt = path
        self.args.a2_calibration_receipt_sha256 = hashlib.sha256(data).hexdigest()


class A2CalibrationEvidence(CalibrationFixture, unittest.TestCase):
    """Receipt and extracted-resource checks use synthetic calibration data only."""

    def setUp(self):
        reviewed = patch.dict(stage_a2_calibration.RELEASE_A2_PAIRS, {"0.0.4": ("Mac17,7-26C62-lite.json", "Mac17,7-26C62-full.json")})
        reviewed.start()
        self.addCleanup(reviewed.stop)
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.sdk_hash = "3" * 64
        self.vellum_hash = "4" * 64
        self.args = SimpleNamespace(source="1" * 40, sdk="9.9.9", pulp="2" * 40,
                                    sdk_archive_sha256=self.sdk_hash, vellum_archive_sha256=self.vellum_hash,
                                    vellum_version="0.2.13", a2_calibration_receipt=None,
                                    a2_calibration_receipt_sha256=None)
        bundles = {fmt: self.root / path for path, fmt in gate.BUNDLES.items()}
        self.prepare_calibration(bundles)
        self.filename = next(iter(self.records))
        self.bundles = {path: (bundles[fmt], False) for path, fmt in gate.BUNDLES.items()}

    def pin_receipt(self, data=None):
        self.write_receipt(data)
        return gate._read_a2_calibration_receipt(self.args, self.sdk_hash, self.vellum_hash)

    def test_exact_five_bundle_receipt_and_resources_pass(self):
        receipt = self.pin_receipt()
        gate._check_a2_calibration_evidence(receipt, self.bundles)

    def test_each_tier_needs_both_measured_lanes_on_every_shape(self):
        # An explicit worker exclusion is valid for diagnostics. No excluded
        # shape can stand in for a complete release measurement.
        timing = self.args.a2_timing_manifest.read_bytes()
        for index in (0, 1):
            for change in ({"worker_unavailable_sha256": "a" * 64}, {"single": None}, {"four": None},
                           {"single": dict(submission_allowance_ns=0, shortest_outer_gap_ns=1)},
                           {"four": dict(submission_allowance_ns=1, shortest_outer_gap_ns=True)}):
                with self.subTest(index=index, change=change):
                    manifest = json.loads(timing)
                    manifest["records"][index]["timings"][-1].update(change)
                    self.assertIsNone(gate.timing_gate.release_pair(_json(manifest), self.records))

    def test_release_margin_matches_strict_native_gap_boundary(self):
        # 9 us plus the 20% reserve and 1200 ns reach 12000 ns over
        # five host callbacks. Native selection needs two ns of room.
        for lane in ("single", "four"):
            for gap in (2400, 2401, 2402):
                manifest = json.loads(self.args.a2_timing_manifest.read_bytes())
                rows = manifest["records"][1]["timings"]
                shape = next(s for s in rows if (s["sample_rate"], s["block_frames"]) == (48000, 128))
                shape[lane]["shortest_outer_gap_ns"] = gap
                with self.subTest(lane=lane, gap=gap):
                    self.assertEqual(gate.timing_gate.release_pair(_json(manifest), self.records),
                                     [LITE, FULL] if gap == 2402 else None)

    def test_each_extracted_executable_must_match_the_reviewed_table(self):
        receipt = self.pin_receipt()
        for path, (bundle, _) in self.bundles.items():
            binary = bundle / "Contents/MacOS" / gate.NAME
            original = binary.read_bytes()
            with self.subTest(path=path):
                binary.write_bytes(b"different executable")
                with self.assertRaisesRegex(ValueError, "arm64 Mach-O"):
                    gate._check_a2_calibration_evidence(receipt, self.bundles)
                binary.write_bytes(original)

    def test_installed_dawn_must_match_receipt(self):
        receipt = self.pin_receipt()
        bundle = next(iter(self.bundles.values()))[0]
        info = bundle / "Contents/Resources/pulp-build-info.json"
        info.write_bytes(_json({"runtime_pins": {"dawn": {"commit": "b" * 40}}}))
        with self.assertRaisesRegex(ValueError, "Dawn revision mismatch"):
            gate._check_a2_calibration_evidence(receipt, self.bundles)

    def test_receipt_requires_independent_timing_manifest(self):
        for field in ("a2_timing_manifest", "a2_timing_manifest_sha256"):
            with self.subTest(field=field), patch.object(self.args, field, None):
                with self.assertRaisesRegex(ValueError, "independently approved timing manifest"):
                    self.pin_receipt()
        other = json.loads(self.receipt_bytes())
        other["timing_manifest_sha256"] = "f" * 64
        with self.assertRaisesRegex(ValueError, "timing provenance mismatch"):
            self.pin_receipt(_json(other))

    def test_resources_without_receipt_cannot_prove_release(self):
        with self.assertRaisesRegex(ValueError, "uncalibrated rehearsal"):
            gate._check_a2_calibration_evidence(None, self.bundles)

    def test_receipt_digest_is_checked_before_parse(self):
        data = self.receipt_bytes().replace(b"calibration and measured timing verified", b"invalid interpretation")
        self.args.a2_calibration_receipt = self.root / "staging-receipt.json"
        self.args.a2_calibration_receipt.write_bytes(data)
        self.args.a2_calibration_receipt_sha256 = "0" * 64
        with self.assertRaisesRegex(ValueError, "SHA-256 mismatch"):
            gate._read_a2_calibration_receipt(self.args, self.sdk_hash, self.vellum_hash)

    def test_receipt_and_digest_are_an_atomic_cli_pair(self):
        self.args.a2_calibration_receipt = self.root / "missing.json"
        with self.assertRaisesRegex(ValueError, "must be supplied together"):
            gate._read_a2_calibration_receipt(self.args, self.sdk_hash, self.vellum_hash)
        self.args.a2_calibration_receipt = None
        self.args.a2_calibration_receipt_sha256 = "0" * 64
        with self.assertRaisesRegex(ValueError, "must be supplied together"):
            gate._read_a2_calibration_receipt(self.args, self.sdk_hash, self.vellum_hash)

    def test_resource_path_is_bound_to_the_exact_extracted_bundle(self):
        formats = json.loads(self.receipt_bytes())
        formats["formats"][0]["resource_path"] = "Applications/Other.app/Contents/Resources/A2Calibration"
        receipt = self.pin_receipt(json.dumps(formats).encode())
        with self.assertRaisesRegex(ValueError, "resource path mismatch"):
            gate._check_a2_calibration_evidence(receipt, self.bundles)

    def test_duplicate_receipt_keys_are_rejected(self):
        valid = self.receipt_bytes().decode()
        duplicate = valid.replace('"schema": "tone3000.a2-calibration-staging-receipt.v2",',
                                  '"schema": "tone3000.a2-calibration-staging-receipt.v2",\n  "schema": "tone3000.a2-calibration-staging-receipt.v2",', 1)
        with self.assertRaisesRegex(ValueError, "duplicate A2 calibration receipt key"):
            self.pin_receipt(duplicate.encode())

    def test_missing_format_and_cross_format_hash_are_rejected(self):
        formats = json.loads(self.receipt_bytes())
        formats["formats"] = formats["formats"][:-1]
        with self.assertRaisesRegex(ValueError, "exactly five formats"):
            self.pin_receipt(json.dumps(formats).encode())
        formats = json.loads(self.receipt_bytes())
        formats["formats"][1]["records"][0]["sha256"] = "6" * 64
        with self.assertRaisesRegex(ValueError, "hashes differ"):
            self.pin_receipt(json.dumps(formats).encode())

    def test_aliased_or_differently_cased_calibration_names_are_rejected(self):
        receipt = self.pin_receipt()
        names = list(self.records)
        alias = self.filename.swapcase()
        for replacement in (names + [alias], [alias] + names[1:]):
            with self.subTest(replacement=replacement), patch.object(os, "listdir", return_value=replacement):
                with self.assertRaisesRegex(ValueError, "resource inventory"):
                    gate._check_a2_calibration_evidence(receipt, self.bundles)

    def test_record_replacement_and_extra_record_are_rejected(self):
        receipt = self.pin_receipt()
        resources = next(iter(self.bundles.values()))[0] / "Contents/Resources/A2Calibration"
        (resources / self.filename).write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "hash mismatch"):
            gate._check_a2_calibration_evidence(receipt, self.bundles)


def preview_payload(args):
    return (b'{"manifest_sha256":"' + args.preview_manifest_sha256.encode() +
            b'","provider_build":"vellum-sdk-0.2.16:libvellum-skia-dawn-provider-2c1717bf17ee",'
            b'"schema":"t3k.a2-preview-records.v1","sdk_version":"1.333.0"}\0')


def preview_fixture(test, args, folders, *, full=False):
    # Synthetic bytes exercise independent authorization, not SDK eligibility.
    names = ["Mac15,14-26C91-lite.json", "Mac15,14-26C91-full.json", "Mac17,7-26C62-lite.json"]
    if full:
        names.append("Mac17,7-26C62-full.json")
    records = {name: ("test " + name).encode() for name in names}
    pins = {name: hashlib.sha256(data).hexdigest() for name, data in records.items()}
    approved = patch.object(preview_records, "REVIEWED", pins)
    approved.start()
    test.addCleanup(approved.stop)
    args.release_class = "preview"
    args.preview_manifest = args.package.parent.resolve() / "preview.json"
    args.preview_manifest.write_text(json.dumps(dict(
        schema="t3k.a2-preview-records.v1", sdk_version="1.333.0", provider_build=preview_records.PROVIDER,
        records=[dict(filename=name, sha256=pin) for name, pin in pins.items()])))
    args.preview_manifest_sha256 = hashlib.sha256(args.preview_manifest.read_bytes()).hexdigest()
    for folder in folders:
        dest = folder / "A2Calibration"
        dest.mkdir()
        for name, data in records.items():
            (dest / name).write_bytes(data)
    # Installer fixtures start with a bare Mach-O header. Staging fixtures
    # also need their catalog section and governed executable digests.
    for fmt, bundle in getattr(test, "bundles", {}).items():
        image = bytearray(arm64_macho(preview_payload(args), prefix=fmt.encode()))
        struct.pack_into("<I", image, 12, 2 if fmt == "Standalone" else 8)
        binary = bundle / "Contents/MacOS" / gate.NAME
        binary.write_bytes(image.replace(b"__t3k_a2_timing\0", b"__t3k_a2_preview"))
    return pins


class ReviewedPreviewPins(unittest.TestCase):
    @unittest.skipUnless(sys.platform == "darwin" and shutil.which("clang++"), "Apple Clang required")
    def test_preview_excludes_strict_approvals_at_the_consumer(self):
        src = Path(__file__).resolve().parents[2] / "native/src"
        host = (src / "A2Host.hpp").read_text()
        self.assertIn('#include "A2ApprovalIdentity.hpp"', host)

        def preprocess(*definitions):
            return subprocess.run(["clang++", "-E", "-P", "-x", "c++", "-std=c++20",
                                   *("-DT3K_HAS_A2_" + macro + "=1" for macro in definitions),
                                   "-I", str(src), "-"], input=b'#include "A2ApprovalIdentity.hpp"\n',
                                  capture_output=True, timeout=30)

        marker = b"T3K-A2-STRICT-CALIBRATION-v1"
        for macros in ((), ("PREVIEW_RECORDS",), ("CALIBRATION_APPROVALS",)):
            result = preprocess(*macros)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(marker in result.stdout, "CALIBRATION_APPROVALS" in macros)
        for incompatible in ("CALIBRATION_APPROVALS", "MEASURED_TIMING_APPROVALS"):
            with self.subTest(incompatible=incompatible):
                result = preprocess("PREVIEW_RECORDS", incompatible)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(b"cannot be combined with strict approvals", result.stderr)

    def test_production_preview_pins(self):
        self.assertEqual(preview_records.REVIEWED, {
            "Mac15,14-26C91-lite.json": "77e914ff448abc109071c4320cf223b8760527ae91d6c85b6ef8d8a9936a6ac3",
            "Mac15,14-26C91-full.json": "09112e37e1c563e10d49062674f6bc0f892a4b5da6004cc8513b54bcd821e2a2",
            "Mac17,7-26C62-lite.json": "5bf2258759b03e8ca4b79beb0c4fc4e4bfa5f51d0b0c59634a855c57f89c9149",
        })


class InstallerChecks(CalibrationFixture, unittest.TestCase):
    def setUp(self):
        # Exercise the GPU checks with the legacy fixtures. Restore the shipped
        # policy for the CPU tests and explicit successor fixtures.
        on_cpu = patch.object(gate, "A2_ON_CPU", False)
        on_cpu.start()
        self.addCleanup(on_cpu.stop)
        reviewed = patch.dict(stage_a2_calibration.RELEASE_A2_PAIRS, {"0.0.4": ("Mac17,7-26C62-lite.json", "Mac17,7-26C62-full.json")})
        reviewed.start()
        self.addCleanup(reviewed.stop)
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        # Only this serial test process creates the synthetic products. Give
        # every fixture, including ancestors and PACE resources, the same
        # default modes (0755 directories, 0644 data) under the private root.
        # Executables and negative controls set their own modes explicitly.
        previous = os.umask(0o022)
        self.addCleanup(os.umask, previous)
        self.args = SimpleNamespace(source="1" * 40, sdk="9.9.9", sdk_archive=self.root / "Pulp SDK.tar.gz",
                                    vellum_version="0.2.13", vellum_archive=self.root / "Vellum SDK.tar.gz",
                                    pulp="2" * 40, team="A" * 10,
                                    package=self.root / "test.pkg")
        self.sdk_libraries = {"lib/libpulp-format-core.a": b"!<arch>\n" + b"format" * 12,
                              "lib/libpulp-gpu-audio.a": b"!<arch>\n" + b"gpu" * 24}
        self.pack_vellum([PROVIDER])
        self.args.vellum_archive_sha256 = hashlib.sha256(self.args.vellum_archive.read_bytes()).hexdigest()
        self.pack_sdk()
        self.args.package.write_bytes(b"stapled installer")
        self.args.package_sha256 = hashlib.sha256(self.args.package.read_bytes()).hexdigest()
        self.bundles = {}
        self.distribution = self.root / "expanded/Distribution"
        document = ET.Element("installer-gui-script", minSpecVersion="2")
        ET.SubElement(document, "title").text = "TONE3000 0.0.4"
        ET.SubElement(document, "organization").text = "com.pulp"
        ET.SubElement(document, "options", {"customize": "always", "require-scripts": "false",
                                            "hostArchitectures": "arm64"})
        descriptions = {"AU": "Logic, GarageBand", "VST3": "Most DAWs", "CLAP": "REAPER, Bitwig",
                        "AAX": "Pro Tools", "Standalone": gate.NAME}
        outline = ET.SubElement(document, "choices-outline")
        for path, fmt in gate.BUNDLES.items():
            suffix = "app" if fmt == "Standalone" else fmt.lower()
            choice_id = "tone3000-native-preview" if fmt == "Standalone" else f"plugin-0-{suffix}"
            component_name = f"{gate.NAME}.{suffix}.pkg"
            receipt = f"com.pulp.TONE3000.{choice_id}.pkg"
            ET.SubElement(outline, "line", choice=choice_id)
            choice = ET.SubElement(document, "choice", id=choice_id, description=descriptions[fmt],
                                   title=gate.NAME if fmt == "Standalone" else fmt)
            ET.SubElement(choice, "pkg-ref", id=receipt)
            ref = ET.SubElement(document, "pkg-ref", id=receipt, version="0.0.4",
                                installKBytes="7", updateKBytes="0")
            ref.text = "#" + quote(component_name)
            metadata = ET.SubElement(document, "pkg-ref", id=receipt)
            bundle_id = gate.BUNDLE_ID if fmt == "Standalone" else f"{gate.BUNDLE_ID}.{fmt.lower()}"
            ET.SubElement(ET.SubElement(metadata, "bundle-version"), "bundle", path=str(path),
                          id=bundle_id, CFBundleVersion="0.0.4", CFBundleShortVersionString="0.0.4")
            component = self.root / "expanded" / component_name
            bundle = component / "Payload" / path
            self.bundles[fmt] = bundle
            contents = bundle / "Contents"
            (contents / "MacOS").mkdir(parents=True)
            (contents / "Resources").mkdir()
            ref = f'<bundle id="{bundle_id}"/>'
            (component / "PackageInfo").write_text(
                f'<pkg-info identifier="{receipt}" version="0.0.4" install-location="/" auth="root" '
                'relocatable="false" format-version="2" postinstall-action="none" overwrite-permissions="true" '
                'generator-version="test"><payload numberOfFiles="12" installKBytes="7"/>'
                f'<bundle path="./{path}" id="{bundle_id}" CFBundleVersion="0.0.4" CFBundleShortVersionString="0.0.4"/>'
                f'<bundle-version>{ref}</bundle-version><upgrade-bundle>{ref}</upgrade-bundle>'
                f'<update-bundle/><atomic-update-bundle/><strict-identifier>{ref if fmt == "Standalone" else ""}'
                '</strict-identifier><relocate/></pkg-info>')
            (component / "Bom").touch()
            binary = contents / "MacOS" / gate.NAME
            kind = 2 if fmt == "Standalone" else 8
            header = struct.pack("<8I", 0xfeedfacf, 0x0100000c, 0, kind, 1, 24, 0, 0)
            binary.write_bytes(header + struct.pack("<II16s", 0x1b, 24, fmt.encode()))
            binary.chmod(0o755)
            (binary.parent / PROVIDER).write_bytes(provider_bytes(signature=b"new signature bytes"))
            (contents / "Info.plist").write_bytes(plistlib.dumps(dict(
                CFBundleIdentifier=bundle_id, CFBundleVersion="0.0.4",
                CFBundlePackageType={"Standalone": "APPL", "AAX": "TDMw"}.get(fmt, "BNDL"),
                CFBundleIconFile="" if fmt == "AAX" else "AppIcon.icns",
                CFBundleShortVersionString="0.0.4", CFBundleExecutable=gate.NAME)))
            if fmt != "AAX":
                (contents / "Resources/AppIcon.icns").write_bytes(b"fixture icon")
            self.record(fmt).write_text(json.dumps({
                "schema": "pulp.build-info.v1", "build": {"type": "Release", "archs": ["arm64"],
                                "min_os": {"platform": "macos", "version": "13.4"}},
                "product": dict(name=gate.NAME, target=gate.TARGET, bundle_id=gate.BUNDLE_ID, format=fmt,
                                version="0.0.4", source_git_sha=self.args.source, source_git_dirty=False),
                "pulp_sdk": dict(version=self.args.sdk, provenance_kind="release", source_git_sha=self.args.pulp,
                                 archive_sha256=self.args.sdk_archive_sha256,
                                 vellum_version=self.args.vellum_version,
                                 vellum_archive_sha256=self.args.vellum_archive_sha256),
                "runtime_pins": {"pulp": dict(sdk_version=self.args.sdk, source_git_sha=self.args.pulp,
                                               source_git_dirty=False, build_type="Release")},
                "bundled_runtime_libraries": [{"component": "Vellum::SkiaDawnProvider", "file": PROVIDER}],
            }))
        ET.ElementTree(document).write(self.distribution)

    def fixture_sdk_pin(self):
        a = self.args
        return gate.ReleaseSDK(a.sdk, a.pulp, a.sdk_archive_sha256,
                               a.vellum_version, a.vellum_archive_sha256)

    def pin_fixture(self):
        # Repacked parser fixtures deliberately exercise validation after pinning.
        approval = patch.object(gate, "APPROVED_SDK", self.fixture_sdk_pin())
        approval.start()
        self.addCleanup(approval.stop)

    def successor_sdk_approval(self):
        return patch.object(gate, "APPROVED_SDK_V005", self.fixture_sdk_pin())

    def pack_sdk(self):
        with tarfile.open(self.args.sdk_archive, "w:gz") as archive:
            for path, data in self.sdk_libraries.items():
                member = tarfile.TarInfo("pulp-sdk/" + path)
                member.size = len(data)
                archive.addfile(member, io.BytesIO(data))
        self.args.sdk_archive_sha256 = hashlib.sha256(self.args.sdk_archive.read_bytes()).hexdigest()
        self.pin_fixture()

    def pack_vellum(self, providers, data=None):
        if data is None:
            data = provider_bytes()
        with tarfile.open(self.args.vellum_archive, "w:gz") as archive:
            for provider in providers:
                member = tarfile.TarInfo("sdk/lib/" + provider)
                member.size = len(data)
                archive.addfile(member, io.BytesIO(data))

    def record(self, fmt):
        return self.bundles[fmt] / "Contents/Resources/pulp-build-info.json"

    SIGN_ONLY = ("The digital signature was verified:\n"
                 "  Signature version: 1\n"
                 "  Product name: Example\n\n"
                 "The binary was signed, but not wrapped.\n")

    def check(self, fail=None, observe=None, argv=None, bom_owner=("0", "0"), *,
              inspect_only=False, vendor_response=SIGN_ONLY):
        def fake_run(*cmd):
            if observe:
                observe(cmd)
            if cmd[0] == fail:
                raise subprocess.CalledProcessError(1, cmd)
            if cmd[0] == gate.WRAPTOOL:
                return vendor_response
            if cmd[0] == "lsbom":
                payload = cmd[-1].parent / "Payload"
                if cmd[1:3] == ("-p", "fmugl"):
                    owner = "\t".join(bom_owner)
                    rows = [f".\t{payload.lstat().st_mode:o}\t{owner}\t"]
                    for path in payload.rglob("*"):
                        target = os.readlink(path) if path.is_symlink() else ""
                        rows.append(f"./{path.relative_to(payload)}\t{path.lstat().st_mode:o}\t{owner}\t{target}")
                    return "\n".join(rows)
                return cmd[-1].read_text() or "\n".join(str(p.relative_to(payload)) for p in payload.rglob("*"))
            if cmd[:2] == ("pkgutil", "--check-signature"):
                return "    1. Developer ID Installer: Example (AAAAAAAAAA)\n"
            if cmd[:2] == ("pkgutil", "--expand-full"):
                shutil.copytree(self.root / "expanded", cmd[-1], symlinks=True)
            return ""
        self.stderr = io.StringIO()
        with patch.object(gate, "run", side_effect=fake_run) as calls, redirect_stderr(self.stderr):
            if argv is None:
                self.receipt = gate.validate(self.args, inspect_only=inspect_only)
            else:
                gate.main(argv)
        return [call.args for call in calls.call_args_list]

    def add_release_evidence(self, inputs=None):
        self.prepare_calibration(self.bundles, inputs)
        self.write_receipt()
        return self.add_pace_signature()

    def cli_args(self):
        argv = [str(self.args.package)]
        for key, value in vars(self.args).items():
            # The staging receipt binds the calibration manifest. Only timing is a separate input.
            if key not in ("package", "a2_calibration_manifest", "a2_calibration_manifest_sha256"):
                argv.extend(["--" + key.replace("_", "-"), str(value)])
        return argv

    def test_apple_only_cli_requires_inspection(self):
        argv = self.cli_args()
        # A signed installer and valid Apple signature did not prevent Pro Tools
        # from rejecting the Apple-only rehearsal with EdenDsigDataMissing.
        with redirect_stdout(io.StringIO()) as output:
            with self.assertRaisesRegex(SystemExit, "retail Pro Tools"):
                self.check(argv=argv)
            self.assertEqual(output.getvalue(), "")
        with redirect_stdout(io.StringIO()) as output:
            calls = self.check(argv=[*argv, "--inspect-only"])
            self.assertEqual(output.getvalue(), "")
            self.assertFalse(any(c[0] == gate.WRAPTOOL for c in calls))

    def test_uncalibrated_pace_cli_and_api_cannot_issue_a_release_receipt(self):
        self.add_pace_signature()
        for interface, argv, error in (("CLI", self.cli_args(), SystemExit), ("API", None, ValueError)):
            with self.subTest(interface=interface), redirect_stdout(io.StringIO()) as output:
                with self.assertRaisesRegex(error, "pinned A2 calibration.*timing"):
                    self.check(argv=argv)
                self.assertEqual(output.getvalue(), "")
                self.assertFalse(hasattr(self, "receipt"))

    def test_uncalibrated_pace_inspection_verifies_signature_without_receipt(self):
        self.add_pace_signature()
        with redirect_stdout(io.StringIO()) as output:
            cli = self.check(argv=[*self.cli_args(), "--inspect-only"])
            api = self.check(inspect_only=True)
        self.assertEqual(output.getvalue(), "")
        self.assertIsNone(self.receipt)
        for calls in (cli, api):
            self.assertEqual(1, sum(cmd[:2] == (gate.WRAPTOOL, "verify") for cmd in calls))

    def test_a_cpu_release_receipt_says_so_and_names_no_gpu_evidence(self):
        self.assertIs(A2_ON_CPU, True)
        self.add_pace_signature()
        with patch.object(gate, "A2_ON_CPU", True), redirect_stdout(io.StringIO()) as output:
            self.check(argv=self.cli_args())
            self.check()
        self.assertEqual(json.loads(output.getvalue()), self.receipt)
        self.assertEqual({k: v for k, v in self.receipt.items() if k.startswith("a2_")}, {"a2_execution": "cpu"})

    def test_a_cpu_release_refuses_calibration_and_timing(self):
        self.add_pace_signature()
        with patch.object(gate, "A2_ON_CPU", True):
            for fmt, section, suffix in withdrawn_timing_cases(self.root, self.args):
                binary = self.bundles[fmt] / "Contents/MacOS" / gate.NAME
                original = binary.read_bytes()
                binary.write_bytes(arm64_macho(section, suffix))
                with self.subTest(fmt=fmt), self.assertRaisesRegex(ValueError, "retains a withdrawn timing approval"):
                    self.check()
                binary.write_bytes(original)
            (self.bundles["VST3"] / "Contents/Resources/A2Calibration").mkdir()
            with self.assertRaisesRegex(ValueError, "Resources inventory|A2Calibration"):
                self.check()
            (self.bundles["VST3"] / "Contents/Resources/A2Calibration").rmdir()
            self.prepare_calibration(self.bundles)
            self.write_receipt()
            with self.assertRaisesRegex(ValueError, "runs A2 on the CPU"):
                self.check()
            with self.assertRaisesRegex(SystemExit, "runs A2 on the CPU"):
                self.check(argv=self.cli_args())

    def test_uncalibrated_inspection_rejects_retained_timing(self):
        for fmt, section, suffix in withdrawn_timing_cases(self.root, self.args):
            with self.subTest(fmt=fmt):
                binary = self.bundles[fmt] / "Contents/MacOS" / gate.NAME
                original = binary.read_bytes()
                try:
                    binary.write_bytes(arm64_macho(section, suffix))
                    with self.assertRaisesRegex(SystemExit, "retains a withdrawn timing approval"):
                        self.check(argv=[*self.cli_args(), "--inspect-only"])
                finally:
                    binary.write_bytes(original)

    def test_calibrated_cli_requires_each_independent_input(self):
        self.add_release_evidence()
        argv = self.cli_args()
        for flag, reason in (
            ("--a2-calibration-receipt", "must be supplied together"),
            ("--a2-calibration-receipt-sha256", "must be supplied together"),
            ("--a2-calibration-provider-build", "independent provider-build pin"),
            ("--a2-timing-manifest", "independently approved timing manifest"),
            ("--a2-timing-manifest-sha256", "independently approved timing manifest"),
        ):
            with self.subTest(missing=flag), redirect_stdout(io.StringIO()) as output:
                index = argv.index(flag)
                with self.assertRaisesRegex(SystemExit, reason):
                    self.check(argv=argv[:index] + argv[index + 2:])
                self.assertEqual(output.getvalue(), "")

    def assert_inspection_only(self, *targets):
        self.add_release_evidence(calibration_targets(*targets))
        with redirect_stdout(io.StringIO()) as output:
            with self.assertRaisesRegex(SystemExit, "supported A2 Lite/Full pair"):
                self.check(argv=self.cli_args())
            with self.assertRaisesRegex(ValueError, "supported A2 Lite/Full pair"):
                self.check()
            self.check(argv=[*self.cli_args(), "--inspect-only"])
            self.check(inspect_only=True)
        self.assertIsNone(self.receipt)
        self.assertEqual(output.getvalue(), "")

    def test_evidence_only_target_cannot_generate_a_release_table(self):
        with self.assertRaisesRegex(ValueError, "no eligible timing approvals"):
            self.add_release_evidence(calibration_targets(("MacBookPro18,4", "26C62", None)))
        self.assertFalse((self.root / "staging-receipt.json").exists())
        for bundle in self.bundles.values():
            self.assertFalse((bundle / "Contents/Resources/A2Calibration").exists())

    def test_one_failed_original_cell_prevents_release(self):
        self.assert_inspection_only((MODEL, OS_BUILD, "full"))

    def without_release_pair_guard(self):
        # The receipt reader now refuses any inventory but the reviewed pair. These
        # tests exercise the supported-pair selection behind it, so lift only that guard.
        guard = patch.object(stage_a2_calibration, "require_release_pair", lambda *args, **kwargs: None)
        guard.start()
        self.addCleanup(guard.stop)

    def test_inventory_beyond_the_reviewed_pair_is_rejected_before_selection(self):
        self.add_release_evidence(calibration_targets((MODEL, OS_BUILD, None), ("Mac9,6", OS_BUILD, None)))
        for inspect_only in (False, True):
            with self.subTest(inspect_only=inspect_only), \
                    self.assertRaisesRegex(ValueError, "inventory must be exactly"):
                self.check(inspect_only=inspect_only)

    def assert_wrong_m5_gpu_cannot_qualify(self, gpu):
        with unchecked_gpu_identity():
            self.add_release_evidence(wrong_gpu_targets(**gpu))
        with self.assertRaisesRegex(ValueError, "target GPU"):
            self.check()
        with self.assertRaisesRegex(ValueError, "target GPU"):
            self.check(inspect_only=True)

    def test_m5_names_with_the_m3_gpu_cannot_qualify(self):
        self.assert_wrong_m5_gpu_cannot_qualify(WRONG_M5_GPUS[0])

    def test_m5_names_with_another_vendor_cannot_qualify(self):
        self.assert_wrong_m5_gpu_cannot_qualify(WRONG_M5_GPUS[1])

    def test_m5_names_with_another_device_cannot_qualify(self):
        self.assert_wrong_m5_gpu_cannot_qualify(WRONG_M5_GPUS[2])

    def test_complete_tiers_cannot_be_combined_across_builds_or_models(self):
        self.without_release_pair_guard()
        self.assert_inspection_only((MODEL, OS_BUILD, "lite"), (MODEL, "25A101", "full"),
                                    ("Mac9,6", OS_BUILD, "full"))

    def test_positive_worker_timing_that_native_selector_refuses_cannot_ship(self):
        records, timing = calibration_targets((MODEL, OS_BUILD, None))
        # Positive, well-formed measurements can still miss the delivery
        # budget. All calibration cells pass. No receipt can be issued.
        timing["records"][1]["timings"][0]["four"]["shortest_outer_gap_ns"] = 1
        self.assertGreater(timing["records"][0]["timings"][0]["four"]["shortest_outer_gap_ns"], 1)
        self.add_release_evidence((records, timing))
        with self.assertRaisesRegex(ValueError, "supported A2 Lite/Full pair"):
            self.check()
        self.check(inspect_only=True)
        self.assertIsNone(self.receipt)

    def assert_excluded_worker_blocks_release(self, index, rate, block):
        records, timing = calibration_targets((MODEL, OS_BUILD, None))
        shape = next(t for t in timing["records"][index]["timings"]
                     if (t["sample_rate"], t["block_frames"]) == (rate, block))
        del shape["single"], shape["four"]
        shape["worker_unavailable_sha256"] = "a" * 64
        rows = timing["records"]
        self.assertEqual(rows[index]["filename"], (LITE, FULL)[index])
        self.assertEqual([sum("single" in t and "four" in t for t in row["timings"]) for row in rows],
                         [8, 9] if index == 0 else [9, 8])
        exclusions = [(row["filename"], t["sample_rate"], t["block_frames"], t["worker_unavailable_sha256"])
                      for row in rows for t in row["timings"] if "worker_unavailable_sha256" in t]
        self.assertEqual(exclusions, [((LITE, FULL)[index], rate, block, "a" * 64)])
        self.add_release_evidence((records, timing))
        with self.assertRaisesRegex(ValueError, "supported A2 Lite/Full pair"):
            self.check()
        self.check(inspect_only=True)
        self.assertIsNone(self.receipt)

    def test_supported_pair_qualifies_alongside_evidence_only_target(self):
        self.without_release_pair_guard()
        self.add_release_evidence(calibration_targets(("MacBookPro18,4", "26C62", None),
                                                      (MODEL, OS_BUILD, None)))
        self.check()
        self.assertEqual(self.receipt["a2_release_pair"], [LITE, FULL])

    def test_cli_emits_exactly_one_receipt_on_success_and_none_on_failure(self):
        self.add_release_evidence()
        argv = self.cli_args()
        with redirect_stdout(io.StringIO()) as output:
            self.check(argv=argv)
        receipt = json.loads(output.getvalue(), object_pairs_hook=gate.unique_fields)
        self.assertEqual(receipt, {
            "schema": "tone3000.installer-validation.v2", "version": "0.0.4",
            "pace_verified_aax_sha256": gate.bundle_sha256(self.bundles["AAX"]),
            "pace_verified": True, "copy_protected": False,
            "bundle_sha256_by_format": {
                fmt: gate.bundle_sha256(self.bundles[fmt]) for fmt in gate.BUNDLES.values()
            },
            "source": self.args.source, "package_size": self.args.package.stat().st_size,
            "package_sha256": self.args.package_sha256, "pulp": self.args.pulp, "sdk": self.args.sdk,
            "sdk_archive_sha256": self.args.sdk_archive_sha256, "vellum_version": self.args.vellum_version,
            "vellum_archive_sha256": self.args.vellum_archive_sha256, "team": self.args.team,
            "a2_calibration_receipt_sha256": self.args.a2_calibration_receipt_sha256,
            "a2_timing_manifest_sha256": self.args.a2_timing_manifest_sha256,
            "a2_release_pair": [LITE, FULL],
        })
        with redirect_stdout(io.StringIO()) as output:
            self.check(argv=[*argv, "--inspect-only"])
            self.assertEqual(output.getvalue(), "")
        for fail in ("spctl", gate.WRAPTOOL, None):
            if fail is None:
                self.args.package.write_bytes(b"replacement")
            with self.subTest(fail=fail), redirect_stdout(io.StringIO()) as output:
                with self.assertRaisesRegex(SystemExit, "FAIL:"):
                    self.check(argv=argv, fail=fail)
                self.assertEqual(output.getvalue(), "")

    def test_retail_aax_requires_both_sign_only_booleans(self):
        self.add_release_evidence()
        self.check()
        for field, bad in (("pace_verified", (None, False, 1, "true")),
                           ("copy_protected", (None, True, 0, "false"))):
            for value in bad:
                record = {**self.receipt, field: value}
                if value is None:
                    del record[field]
                with self.subTest(field=field, value=value), self.assertRaisesRegex(ValueError, "PACE"):
                    gate.require_retail_aax(record)

    def test_real_invocation_collects_vendor_stderr_without_echoing_it(self):
        result = self.SIGN_ONLY.encode() + b"Verification failed.\n"
        with patch.object(subprocess, "check_output", return_value=result) as call:
            command = (gate.WRAPTOOL, "verify", "--in", self.bundles["AAX"])
            output = gate.run(*command)
            call.assert_called_once_with(command, stdin=subprocess.DEVNULL, stderr=subprocess.STDOUT)
            with self.assertRaisesRegex(ValueError, "PACE sign-only"):
                gate.require_sign_only(output)

    def test_vendor_success_exit_alone_cannot_prove_sign_only(self):
        self.add_release_evidence()
        argv = self.cli_args()
        for response in ("", "The digital signature was verified:\n",
                         "The binary was signed, but not wrapped.\n",
                         self.SIGN_ONLY.replace("signed, but not wrapped", "signed and wrapped"),
                         self.SIGN_ONLY + "The binary was signed and wrapped.\n",
                         self.SIGN_ONLY + "The binary was signed, but not wrapped.\n",
                         self.SIGN_ONLY + "Verification failed.\n",
                         self.SIGN_ONLY + "  Signer name: Example\rSignature invalid.\n"):
            with self.subTest(response=response), redirect_stdout(io.StringIO()) as output:
                with self.assertRaisesRegex(SystemExit, "PACE sign-only"):
                    self.check(argv=argv, vendor_response=response)
                self.assertEqual("", output.getvalue())

    def test_vendor_output_stays_private_and_sign_only(self):
        prefix = "Using the default wraptool account for this operation: example\n"
        self.add_release_evidence()
        self.check(vendor_response=prefix + self.SIGN_ONLY)
        self.assertNotIn("example", self.stderr.getvalue())
        self.assertNotIn("example", json.dumps(self.receipt))
        self.assertIs(self.receipt["pace_verified"], True)
        self.assertIs(self.receipt["copy_protected"], False)

    def test_calibrated_cli_rejects_changed_resources_or_linked_timing_in_each_payload(self):
        self.add_release_evidence()
        argv = self.cli_args()
        for fmt, bundle in self.bundles.items():
            record = bundle / "Contents/Resources/A2Calibration" / next(iter(self.records))
            binary = bundle / "Contents/MacOS" / gate.NAME
            for path, reason in ((record, "A2 calibration record hash mismatch"),
                                 (binary, "mismatched timing")):
                with self.subTest(fmt=fmt, file=path.name), redirect_stdout(io.StringIO()) as output:
                    original = path.read_bytes()
                    try:
                        path.write_bytes(original[:-1] + bytes([original[-1] ^ 1]))
                        with self.assertRaisesRegex(SystemExit, reason):
                            self.check(argv=argv)
                        self.assertEqual(output.getvalue(), "")
                    finally:
                        path.write_bytes(original)

    def test_apple_only_cannot_issue_a_release_receipt_via_the_api(self):
        with self.assertRaisesRegex(ValueError, "retail Pro Tools"):
            self.check(inspect_only=False)
        self.assertFalse(hasattr(self, "receipt"))

    def test_all_bundles_and_package_checked_during_apple_only_inspection(self):
        calls = self.check(inspect_only=True)
        self.assertIsNone(self.receipt)
        self.assertEqual(5, sum(c[0] == "codesign" and "--strict" in c and "--deep" in c for c in calls))
        self.assertEqual(5, sum(c[0] == "codesign" and c[-1].name == PROVIDER and "--strict" in c
                                and any(str(arg).startswith("-R=") for arg in c) for c in calls))
        self.assertEqual(5, sum(c[:2] == ("lsbom", "-s") for c in calls))
        self.assertEqual(5, sum(c[:3] == ("lsbom", "-p", "fmugl") for c in calls))
        snapshot, = [cmd[-1] for cmd in calls if cmd[:2] == ("pkgutil", "--check-signature")]
        self.assertNotEqual(snapshot, self.args.package.resolve())
        self.assertIn(("xcrun", "stapler", "validate", snapshot), calls)
        self.assertIn(("spctl", "--assess", "--type", "install", snapshot), calls)
        expanded, = [cmd[-1] for cmd in calls if cmd[:3] == ("pkgutil", "--expand-full", snapshot)]
        self.assertNotEqual(expanded.parent, snapshot.parent)
        self.assertFalse(expanded.exists())
        self.assertFalse(snapshot.exists())
        self.assertFalse(any(c[0] == gate.WRAPTOOL for c in calls))
        self.assertIn("AAX is Apple-signed only", self.stderr.getvalue())

    @unittest.skipUnless(all(shutil.which(tool) for tool in ("pkgbuild", "productbuild", "pkgutil")),
                         "requires macOS installer tools")
    def test_native_productbuild_manifest_with_synthetic_payloads(self):
        (self.bundles["AAX"] / "Contents/Factory Presets").mkdir()
        self.build_native_product()
        component = self.root / "productbuild" / f"{gate.NAME}.aax.pkg"
        aax = next(path for path, fmt in gate.BUNDLES.items() if fmt == "AAX")
        self.assertTrue((component / "Payload" / aax / "Contents/Factory Presets").is_dir())

    def build_native_product(self):
        # Exercise Apple's actual metadata and URL encoding. No signing or installation.
        document = ET.parse(self.distribution)
        root = document.getroot()
        root.set("minSpecVersion", "2")
        for ref in root.findall("pkg-ref"):
            if "version" not in ref.attrib:
                root.remove(ref)  # productbuild must generate these from the bundle plists.
                continue
            del ref.attrib["installKBytes"], ref.attrib["updateKBytes"]
            ref.text = unquote(ref.text[1:])
            payload = self.root / "expanded" / ref.text / "Payload"
            subprocess.run(["pkgbuild", "--root", payload, "--identifier", ref.get("id"),
                            "--version", "0.0.4", "--install-location", "/", self.root / ref.text],
                           check=True, stdout=subprocess.DEVNULL)
        source = self.root / "distribution.xml"
        archive = self.root / "synthetic.pkg"
        expanded = self.root / "productbuild"
        document.write(source, encoding="utf-8", xml_declaration=True)
        subprocess.run(["productbuild", "--distribution", source, "--package-path", self.root, archive],
                       check=True, stdout=subprocess.DEVNULL)
        subprocess.run(["pkgutil", "--expand-full", archive, expanded], check=True)
        self.assertEqual(5, len(ET.parse(expanded / "Distribution").findall("pkg-ref[bundle-version]")))
        components = gate.check_distribution(expanded)
        self.assertEqual(5, len(components))
        for name, (receipt, path, pace) in components.items():
            component = expanded / name
            self.assertTrue((component / "PackageInfo").read_bytes().startswith(b"<?xml "))
            gate.check_package_info(component, receipt, path, pace)

    def add_pace_signature(self, fmt="AAX"):
        bundle = self.bundles[fmt]
        inner = bundle / "Contents/__Pace_Eden.bundle"
        path = inner / "Contents/Resources/Signatures/codesign.dsig"
        path.parent.mkdir(parents=True)
        path.write_bytes(b"signed fixture")
        resources = inner / "Contents/_CodeSignature/CodeResources"
        resources.parent.mkdir()
        resources.write_bytes(b"synthetic envelope")
        binary = inner / "Contents/MacOS/__Pace_Eden"
        binary.parent.mkdir()
        binary.write_bytes(b"synthetic fixture")
        binary.chmod(0o755)
        plist = dict(CFBundleIdentifier="com.paceap.eden.dsig.bundle", CFBundlePackageType="BNDL",
                     CFBundleVersion="6.0.1.6847", CFBundleShortVersionString="6.0.1 GM (b6847, f802503d)",
                     CFBundleExecutable="__Pace_Eden")
        (inner / "Contents/Info.plist").write_bytes(plistlib.dumps(plist))
        link = bundle / "Contents/Resources/__Pace_Eden/Signatures/codesign.dsig"
        link.parent.mkdir(parents=True)
        link.symlink_to("../../../__Pace_Eden.bundle/Contents/Resources/Signatures/codesign.dsig")
        doc = ET.parse(self.distribution)
        parent = next(node for node in doc.findall("pkg-ref/bundle-version")
                      if node[0].get("path").endswith(bundle.name))
        ET.SubElement(parent, "bundle", path=parent[0].get("path") + "/Contents/__Pace_Eden.bundle",
                      id=plist["CFBundleIdentifier"], CFBundleVersion=plist["CFBundleVersion"],
                      CFBundleShortVersionString=plist["CFBundleShortVersionString"])
        doc.write(self.distribution)
        package_path = self.root / "expanded" / f"{gate.NAME}.{fmt.lower()}.pkg" / "PackageInfo"
        package = ET.parse(package_path)
        item = parent[1]
        package.getroot().insert(2, ET.Element("bundle", dict(item.attrib, path="./" + item.get("path"))))
        package.write(package_path)
        return link, path

    def test_pace_link_and_nested_signature_are_checked_only_in_aax(self):
        self.add_release_evidence()
        calls = self.check()
        inner = [c for c in calls if c[0] == "codesign" and c[-1].name == "__Pace_Eden.bundle"]
        self.assertEqual(1, len(inner))
        self.assertIn("--strict", inner[0])
        self.assertTrue(any("AAAAAAAAAA" in str(arg) for arg in inner[0]))
        self.assertEqual([c for c in calls if c[0] == gate.WRAPTOOL],
                         [(gate.WRAPTOOL, "verify", "--in", inner[0][-1].parents[1])])
        self.assertNotIn("AAX is Apple-signed only", self.stderr.getvalue())
        self.add_pace_signature("AU")
        with self.assertRaisesRegex(ValueError, "Distribution metadata|unexpected link"):
            self.check()

    def test_no_undeclared_pace_members_in_any_format(self):
        for fmt, bundle in self.bundles.items():
            for directory, name in (("Contents/__Pace_Eden.bundle", "Info.plist"),
                                    ("Contents/Resources/__PACE_EDEN", "signature"),
                                    ("Contents/Resources/Unrelated", "codesign.dsig"),
                                    ("Contents/Resources/Other", "SIGNATURES")):
                root = bundle / directory
                root.mkdir()
                (root / name).write_bytes(b"undeclared")
                try:
                    with self.subTest(fmt=fmt, directory=directory), self.assertRaisesRegex(ValueError, "PACE"):
                        self.check()
                finally:
                    shutil.rmtree(root)
        link, target = self.add_pace_signature()
        for directory in (link.parent, target.parent, target.parent.parent):
            with self.subTest(directory=directory):
                extra = directory / "extra.bin"
                extra.write_bytes(b"unexpected")
                with self.assertRaisesRegex(ValueError, "PACE"):
                    self.check()
                extra.unlink()
        for name in ("__Pace_Eden.bundle", "__pace_eden", "CodeSign.dsig", "Signatures"):
            with self.subTest(name=name):
                extra = self.bundles["AAX"] / "Contents/MacOS" / name
                extra.write_bytes(b"unrelated")
                with self.assertRaisesRegex(ValueError, "PACE"):
                    self.check()
                extra.unlink()

    def test_au_cannot_declare_a_pace_signatures_file(self):
        (self.bundles["AU"] / "Contents/Resources/SIGNATURES").write_bytes(b"undeclared")
        with self.assertRaisesRegex(ValueError, "PACE"):
            self.check()

    def test_no_alternate_link_or_pace_target(self):
        link, path = self.add_pace_signature()
        target = os.readlink(link)
        for replacement in ("../other", str(path), "./" + target, target.replace("codesign", "other")):
            with self.subTest(replacement=replacement):
                link.unlink()
                link.symlink_to(replacement)
                with self.assertRaisesRegex(ValueError, "unexpected link"):
                    self.check()
        link.unlink()
        link.symlink_to(target)
        extra = link.with_name("other.dsig")
        extra.symlink_to(target)
        with self.assertRaisesRegex(ValueError, "unexpected link"):
            self.check()
        extra.unlink()
        path.write_bytes(b"PULP_PARTIAL_REPAINT")
        with self.assertRaisesRegex(ValueError, "forbidden marker"):
            self.check()
        path.write_bytes(b"")
        with self.assertRaisesRegex(ValueError, "PACE signature"):
            self.check()
        path.unlink()
        path.symlink_to("../../Info.plist")
        with self.assertRaisesRegex(ValueError, "unexpected link|PACE signature"):
            self.check()
        path.unlink()
        with self.assertRaisesRegex(ValueError, "PACE signature|unexpected empty directory"):
            self.check()

    def test_pace_link_rejects_hardlinked_or_indirect_signature(self):
        link, path = self.add_pace_signature()
        self.assertEqual(os.readlink(link), gate.check_pace_link(link, self.bundles["AAX"], "AAX"))
        alias = self.root / "other.dsig"
        os.link(path, alias)
        with self.assertRaisesRegex(ValueError, "PACE signature"):
            gate.check_pace_link(link, self.bundles["AAX"], "AAX")
        alias.unlink()
        outside = self.root / "relocated"
        path.parent.rename(outside)
        path.parent.symlink_to(outside, target_is_directory=True)
        with self.assertRaisesRegex(ValueError, "unexpected link"):
            self.check()

    def test_pace_metadata_and_signed_bundle_must_match(self):
        link, path = self.add_pace_signature()
        original = self.distribution.read_bytes()
        for field in ("path", "id", "CFBundleVersion", "CFBundleShortVersionString", "extra", "absent"):
            with self.subTest(field=field):
                doc = ET.fromstring(original)
                version = next(node for node in doc.findall("pkg-ref/bundle-version") if len(node) == 2)
                if field == "absent":
                    version.remove(version[1])
                else:
                    version[1].set(field, "unexpected")
                ET.ElementTree(doc).write(self.distribution)
                with self.assertRaisesRegex(ValueError, "PACE|PackageInfo|Distribution metadata"):
                    self.check()
        self.distribution.write_bytes(original)
        link.unlink()
        link.write_bytes(path.read_bytes())
        with self.assertRaisesRegex(ValueError, "PACE"):
            self.check()

    @unittest.skipUnless(all(shutil.which(tool) for tool in ("pkgbuild", "productbuild", "pkgutil", "lsbom", "xattr")),
                         "requires macOS installer tools")
    def test_native_pace_link_and_nested_metadata_survive_packaging(self):
        link, path = self.add_pace_signature()
        if "com.apple.provenance" in gate.run("xattr", "-r", self.root / "expanded"):
            self.skipTest("run with /usr/bin/python3 over clean SSH to isolate the PACE link")
        self.build_native_product()
        # Match the canonical snapshot path used by validate() on macOS.
        expanded = self.root.resolve() / "productbuild"
        component = expanded / f"{gate.NAME}.aax.pkg"
        payload = component / "Payload"
        members = gate.run("lsbom", "-s", component / "Bom").splitlines()
        aax = next(rel for rel, fmt in gate.BUNDLES.items() if fmt == "AAX")
        for entry in (link, path):
            relative = aax / entry.relative_to(self.bundles["AAX"])
            self.assertIn("./" + str(relative), members)
            self.assertEqual(entry.is_symlink(), (payload / relative).is_symlink())
        with patch.object(gate, "check_bundle") as check, patch("builtins.print"):
            gate.check_payloads(expanded, self.args, "", "", None)
            self.assertEqual(5, check.call_count)

    def test_pace_package_info_must_match_distribution_and_plist(self):
        self.add_pace_signature()
        package = self.root / "expanded" / f"{gate.NAME}.aax.pkg" / "PackageInfo"
        original = package.read_bytes()
        for field in ("path", "id", "CFBundleVersion", "CFBundleShortVersionString", "absent", "duplicate"):
            with self.subTest(field=field):
                doc = ET.fromstring(original)
                inner = doc.findall("bundle")[1]
                if field == "absent":
                    doc.remove(inner)
                elif field == "duplicate":
                    doc.append(inner)
                else:
                    inner.set(field, "unexpected")
                ET.ElementTree(doc).write(package)
                with self.assertRaisesRegex(ValueError, "PackageInfo"):
                    self.check()

    def test_pace_case_variants_do_not_match_literal_bundle_entries(self):
        _, target = self.add_pace_signature()
        inner = self.bundles["AAX"] / "Contents/__Pace_Eden.bundle"
        for entry in (inner, target, inner / "Contents/Info.plist", inner / "Contents/MacOS/__Pace_Eden"):
            with self.subTest(entry=entry):
                renamed = entry.with_name(entry.name.upper())
                entry.rename(renamed)
                try:
                    with self.assertRaisesRegex(ValueError, "PACE"):
                        self.check()
                finally:
                    renamed.rename(entry)

    def test_matching_bom_cannot_authorize_world_writable_members(self):
        payload = self.root / "expanded" / f"{gate.NAME}.au.pkg" / "Payload"
        binary = self.bundles["AU"] / "Contents/MacOS" / gate.NAME
        for entry in (payload, payload / "Library", binary.parent, binary):
            original = entry.stat().st_mode
            try:
                entry.chmod(0o777)
                with self.subTest(entry=entry), self.assertRaisesRegex(ValueError, "world-writable"):
                    self.check()
            finally:
                entry.chmod(original)

    def test_root_owned_payload_requires_ordinary_user_access(self):
        self.add_release_evidence()
        app = self.bundles["Standalone"]
        binary = app / "Contents/MacOS" / gate.NAME
        provider = binary.parent / PROVIDER
        pace = self.bundles["AAX"] / gate.PACE_BINARY
        self.check()
        for entry, mode in ((app, 0o700), (app.parent, 0o700), (binary, 0o700), (binary, 0o744),
                            (provider, 0o600), (provider, 0o664), (pace, 0o700), (pace, 0o644)):
            original = entry.stat().st_mode
            try:
                entry.chmod(mode)
                with self.subTest(entry=entry, mode=oct(mode)), self.assertRaisesRegex(ValueError, "installed mode"):
                    self.check()
            finally:
                entry.chmod(original)
        binary.chmod(0o555)
        provider.chmod(0o444)
        self.check()

    def test_bom_rejects_untrusted_owner_or_group(self):
        for owner in (("501", "0"), ("0", "20")):
            with self.subTest(owner=owner), self.assertRaisesRegex(ValueError, "BOM ownership"):
                self.check(bom_owner=owner)

    def test_matching_bom_cannot_authorize_setuid_or_setgid(self):
        _, target = self.add_release_evidence()
        payload = self.root / "expanded" / f"{gate.NAME}.aax.pkg" / "Payload"
        binary = self.bundles["AAX"] / "Contents/MacOS" / gate.NAME
        # Some filesystems clear these bits on chmod. Supply the same mode to
        # the fake lsbom and the validator without following the PACE link.
        lstat = Path.lstat

        def privileged_mode(entry):
            info = lstat(entry)
            if entry.parts[-len(suffix):] == suffix:
                return os.stat_result((info.st_mode | bit, *info[1:]))
            return info

        self.check()
        for path in (binary, binary.parent, payload, target):
            suffix = path.relative_to(self.distribution.parent).parts
            member = "." if path == payload else "./" + str(path.relative_to(payload))
            for bit in (stat.S_ISUID, stat.S_ISGID):
                with self.subTest(member=member, bit=oct(bit)), patch.object(Path, "lstat", privileged_mode):
                    with self.assertRaisesRegex(ValueError, "setuid|setgid") as error:
                        self.check()
                    self.assertTrue(str(error.exception).endswith(": " + member))

    def make_install_bom(self, directory):
        # mkbom preserves local ownership. Rebuild its native rows with the
        # root:wheel IDs that pkgbuild uses for the installation destination.
        with tempfile.TemporaryDirectory() as work:
            local = Path(work) / "local"
            listing = Path(work) / "rows"
            subprocess.run(["mkbom", directory / "Payload", local], check=True)
            rows = []
            for line in gate.run("lsbom", local).splitlines():
                fields = line.split("\t")
                fields[2] = "0/0"
                rows.append("\t".join(fields))
            listing.write_text("\n".join(rows) + "\n")
            subprocess.run(["mkbom", "-i", listing, directory / "Bom"], check=True)

    @unittest.skipUnless(all(shutil.which(tool) for tool in ("mkbom", "lsbom")), "requires macOS BOM tools")
    def test_apple_only_aax_still_requires_full_bom_modes(self):
        component = self.root / "expanded" / f"{gate.NAME}.aax.pkg"
        payload = component / "Payload"
        self.make_install_bom(component)
        paths = gate.check_bom(component, payload, gate.run)
        gate.check_bom_types(component, payload, paths, gate.run)
        subprocess.run(["mkbom", "-s", payload, component / "Bom"], check=True)
        paths = gate.check_bom(component, payload, gate.run)
        with self.assertRaisesRegex(ValueError, "BOM mode or link mismatch"):
            gate.check_bom_types(component, payload, paths, gate.run)

    @unittest.skipUnless(all(shutil.which(tool) for tool in ("mkbom", "lsbom")), "requires macOS BOM tools")
    def test_native_bom_must_match_link_type_and_exact_destination(self):
        link, target = self.add_pace_signature()
        component = self.root / "expanded" / f"{gate.NAME}.aax.pkg"
        for directory in (self.root / "expanded").glob("*.pkg"):
            self.make_install_bom(directory)

        def inspect():
            with patch.object(gate, "check_bundle"), patch("builtins.print"):
                gate.check_payloads(self.root.resolve() / "expanded", self.args, "", "", None)

        inspect()
        original_mode = target.stat().st_mode
        target.chmod(original_mode ^ 0o100)
        with self.assertRaisesRegex(ValueError, "BOM"):
            inspect()
        target.chmod(original_mode)
        original_link, original_data = os.readlink(link), target.read_bytes()
        for member, change in ((link, "../../../Info.plist"), (link, None), (target, "../../Info.plist")):
            with self.subTest(member=member, change=change):
                member.unlink()
                if change is None:
                    member.write_bytes(original_data)
                else:
                    member.symlink_to(change)
                self.make_install_bom(component)
                member.unlink()
                if member == link:
                    member.symlink_to(original_link)
                else:
                    member.write_bytes(original_data)
                with self.assertRaisesRegex(ValueError, "BOM"):
                    inspect()

    @unittest.skipUnless(all(shutil.which(tool) for tool in ("mkbom", "lsbom")), "requires macOS BOM tools")
    def test_pace_hardlinked_files_are_rejected(self):
        self.add_pace_signature()
        for directory in (self.root / "expanded").glob("*.pkg"):
            self.make_install_bom(directory)
        root = self.bundles["AAX"] / "Contents/__Pace_Eden.bundle/Contents"
        for path in (root / "Info.plist", root / "MacOS/__Pace_Eden"):
            with self.subTest(path=path):
                alias = self.root / "alias"
                os.link(path, alias)
                try:
                    with patch.object(gate, "check_bundle"), patch("builtins.print"):
                        with self.assertRaisesRegex(ValueError, "hardlink"):
                            gate.check_payloads(self.root / "expanded", self.args, "", "", None)
                finally:
                    alias.unlink()

    def test_missing_au(self):
        shutil.rmtree(self.bundles["AU"])
        with self.assertRaisesRegex(ValueError, "missing formats.*AU"):
            self.check()

    def test_one_provider_required_per_bundle(self):
        library = self.bundles["AAX"] / "Contents/MacOS" / PROVIDER
        for name in ("missing", "duplicate", "renamed", "wrong directory"):
            with self.subTest(name=name):
                path = library.with_name("libvellum-skia-dawn-provider-001122334455.dylib")
                if name == "wrong directory":
                    path = self.bundles["AAX"] / "Contents/Resources" / PROVIDER
                if name != "missing":
                    path.write_bytes(library.read_bytes())
                if name != "duplicate":
                    library.unlink()
                with self.assertRaisesRegex(ValueError, "Vellum provider"):
                    self.check()
            path.unlink(missing_ok=True)
            library.write_bytes(provider_bytes())

    def test_provider_record_must_match_the_shipped_binary(self):
        path = self.record("AU")
        info = json.loads(path.read_text())
        provider = info["bundled_runtime_libraries"][0]
        for declarations in ([], [provider, provider], [dict(provider, file="other.dylib")],
                             [dict(provider, component="other")], [provider, dict(provider, component="other")]):
            with self.subTest(declarations=declarations):
                info["bundled_runtime_libraries"] = declarations
                path.write_text(json.dumps(info))
                with self.assertRaisesRegex(ValueError, "Vellum provider"):
                    self.check()

    def test_provider_code_must_match_the_verified_archive_even_after_signing(self):
        library = self.bundles["VST3"] / "Contents/MacOS" / PROVIDER
        for data in (provider_bytes(content=b"pinned SDK Bytes"), provider_bytes()[:-1], b""):
            with self.subTest(size=len(data)):
                library.write_bytes(data)
                with self.assertRaisesRegex(ValueError, "Vellum provider"):
                    self.check()

    def test_provider_rejects_arm64e_subtype_even_with_matching_archive(self):
        image = bytearray(provider_bytes())
        struct.pack_into("<I", image, 8, 2)  # CPU_SUBTYPE_ARM64E
        self.pack_vellum([PROVIDER], bytes(image))
        self.args.vellum_archive_sha256 = hashlib.sha256(self.args.vellum_archive.read_bytes()).hexdigest()
        self.pin_fixture()
        for fmt, bundle in self.bundles.items():
            (bundle / "Contents/MacOS" / PROVIDER).write_bytes(image)
            record = json.loads(self.record(fmt).read_text())
            record["pulp_sdk"]["vellum_archive_sha256"] = self.args.vellum_archive_sha256
            self.record(fmt).write_text(json.dumps(record))
        with self.assertRaisesRegex(ValueError, "arm64 Vellum provider layout"):
            self.check()

    def test_provider_load_commands_must_be_aligned_individually_and_in_total(self):
        gate.provider_digest(provider_bytes(extra_sizes=(24,)))
        for lengths in ((9,), (9, 15)):  # Second case has an aligned total.
            with self.subTest(lengths=lengths), self.assertRaisesRegex(ValueError, "arm64 Vellum provider layout"):
                gate.provider_digest(provider_bytes(extra_sizes=lengths))

    def test_provider_segment_must_contain_its_own_header(self):
        image = bytearray(provider_bytes(extra_sizes=(8,)))
        struct.pack_into("<I", image, 32, 0x19)  # truncated LC_SEGMENT_64
        with self.assertRaisesRegex(ValueError, "arm64 Vellum provider layout"):
            gate.provider_digest(image)

    def test_signing_size_fields_must_agree_with_file_layout(self):
        for field in (64, 80, 116):  # __LINKEDIT vmsize and filesize, LC_CODE_SIGNATURE datasize
            image = bytearray(provider_bytes())
            image[field] ^= 1
            with self.subTest(field=field), self.assertRaisesRegex(ValueError, "Vellum provider layout"):
                gate.provider_digest(image)

    def test_provider_comes_from_the_archive_snapshot_that_was_hashed(self):
        verify = gate.verified_archive_sha256

        def replace_after_hashing(name, path, *args):
            digest = verify(name, path, *args)
            if path == self.args.vellum_archive:
                replacement = provider_bytes(content=b"different image!")
                self.pack_vellum([PROVIDER], replacement)
                for bundle in self.bundles.values():
                    (bundle / "Contents/MacOS" / PROVIDER).write_bytes(replacement)
            return digest

        with patch.object(gate, "verified_archive_sha256", side_effect=replace_after_hashing), \
                self.assertRaisesRegex(ValueError, "Vellum provider differs from SDK"):
            self.check()

    def test_vellum_archive_requires_one_provider(self):
        for names in ([], [PROVIDER, PROVIDER]):
            with self.subTest(names=names):
                self.pack_vellum(names)
                digest = hashlib.sha256(self.args.vellum_archive.read_bytes()).hexdigest()
                self.args.vellum_archive_sha256 = digest
                self.pin_fixture()
                for fmt in self.bundles:
                    record = json.loads(self.record(fmt).read_text())
                    record["pulp_sdk"]["vellum_archive_sha256"] = digest
                    self.record(fmt).write_text(json.dumps(record))
                with self.assertRaisesRegex(ValueError, "Vellum provider"):
                    self.check()

    def test_unauthorized_payload_directories_are_rejected(self):
        payload = self.root / "expanded" / f"{gate.NAME}.au.pkg" / "Payload"
        for relative in ("extra", "Library/Audio/unexpected", "Library/Audio/Plug-Ins/VST3",
                         "Library/Audio/Plug-Ins/Components/Stale.component"):
            with self.subTest(relative=relative):
                path = payload / relative
                path.mkdir()
                try:
                    with self.assertRaisesRegex(ValueError, "extra path"):
                        self.check()
                finally:
                    path.rmdir()

    def test_only_expected_empty_factory_preset_directory_is_allowed(self):
        self.add_release_evidence()
        (self.bundles["AAX"] / "Contents/Factory Presets").mkdir()
        self.check()
        for fmt, relative in (("AU", "Contents/Factory Presets"), ("AAX", "Contents/Resources/Empty")):
            with self.subTest(fmt=fmt):
                path = self.bundles[fmt] / relative
                path.mkdir()
                try:
                    with self.assertRaisesRegex(ValueError, "unexpected empty directory"):
                        self.check()
                finally:
                    path.rmdir()

    def test_resources_accept_the_format_allowlist_and_distribution_material(self):
        for fmt, bundle in self.bundles.items():
            resources = bundle / "Contents/Resources"
            control_fmt = "AUv2" if fmt == "AU" else fmt
            files = set(gate.RESOURCE_DISTRIBUTION_FILES) - {"ModelNotices", "pulp-build-info.json"}
            files.update({
                f"Tone3000Native.{control_fmt}.control-shipping.json",
                f"Tone3000Native.{control_fmt}.control-shipping-report.json",
            })
            created = []
            for name in files:
                path = resources / name
                path.write_bytes(b"allowed resource")
                created.append(path)
            notices = resources / "ModelNotices"
            notices.mkdir()
            created.append(notices)
            for name in gate.MODEL_NOTICE_FILES:
                path = notices / name
                path.write_bytes(b"allowed notice")
                created.append(path)
            try:
                with self.subTest(fmt=fmt):
                    self.check(inspect_only=True)
            finally:
                for path in reversed(created):
                    if path.is_dir() and not path.is_symlink():
                        path.rmdir()
                    else:
                        path.unlink()

    def test_resources_reject_unapproved_siblings_nested_directories_and_links(self):
        for fmt, bundle in self.bundles.items():
            resources = bundle / "Contents/Resources"
            cases = (
                ("unapproved.txt", lambda path: path.write_bytes(b"unexpected")),
                ("Unapproved", lambda path: (path.mkdir(), (path / "nested").write_bytes(b"unexpected"))),
                ("empty", lambda path: path.mkdir()),
                ("PulpBuildInfo.json", lambda path: path.write_bytes(b"alternate spelling")),
            )
            for name, create in cases:
                path = resources / name
                with self.subTest(fmt=fmt, name=name):
                    create(path)
                    try:
                        with self.assertRaisesRegex(ValueError, "Resources inventory|unexpected empty directory"):
                            self.check()
                    finally:
                        if path.is_dir() and not path.is_symlink():
                            shutil.rmtree(path)
                        else:
                            path.unlink()
            link = resources / "pulp-build-info.json"
            original = link.read_bytes()
            link.unlink()
            link.symlink_to(resources / "resource-target")
            (resources / "resource-target").write_bytes(original)
            try:
                with self.subTest(fmt=fmt, name="allowed-name-symlink"), \
                        self.assertRaisesRegex(ValueError, "Resources inventory|invalid Resources file|unexpected link"):
                    self.check()
            finally:
                link.unlink()
                (resources / "resource-target").unlink()
                link.write_bytes(original)

    def test_unrelated_expanded_root_entries_are_rejected(self):
        root = self.root / "expanded"
        (root / "unexpected").mkdir()
        with self.assertRaisesRegex(ValueError, "unexpected top-level"):
            self.check()
        (root / "unexpected").rmdir()
        (root / "._Distribution").write_bytes(b"sidecar")
        with self.assertRaisesRegex(ValueError, "unexpected top-level"):
            self.check()

    def test_install_scripts_cannot_change_the_verified_payload(self):
        component = self.root / "expanded" / f"{gate.NAME}.au.pkg"
        scripts = component / "Scripts"
        scripts.mkdir()
        with self.assertRaisesRegex(ValueError, "component files"):
            self.check()
        scripts.rmdir()
        info = ET.parse(component / "PackageInfo")
        ET.SubElement(ET.SubElement(info.getroot(), "scripts"), "postinstall", file="./after")
        info.write(component / "PackageInfo")
        with self.assertRaisesRegex(ValueError, "install scripts"):
            self.check()

    @unittest.skipUnless(all(shutil.which(tool) for tool in ("pkgbuild", "productbuild", "pkgutil", "lsbom", "xattr")),
                         "requires macOS installer tools")
    def test_native_unrelated_empty_directory_survives_packaging_and_is_rejected(self):
        payload = self.root / "expanded" / f"{gate.NAME}.au.pkg" / "Payload"
        (payload / "unrelated").mkdir()
        if "com.apple.provenance" in gate.run("xattr", "-r", payload):
            self.skipTest("run with /usr/bin/python3 over clean SSH to isolate unrelated directories")
        self.build_native_product()
        expanded = self.root / "productbuild"
        component = expanded / f"{gate.NAME}.au.pkg"
        self.assertTrue((component / "Payload/unrelated").is_dir())
        self.assertIn("./unrelated", gate.run("lsbom", "-s", component / "Bom").splitlines())
        with patch.object(gate, "check_bundle"), self.assertRaisesRegex(ValueError, "extra path"):
            gate.check_payloads(expanded, self.args, None, None, None)

    def test_duplicate_bundle(self):
        expanded = self.root / "expanded"
        other = expanded / f"{gate.NAME}.clap.pkg" / "Payload"
        shutil.copytree(self.bundles["AU"], other / "Library/Audio/Plug-Ins/Components" / self.bundles["AU"].name)
        with self.assertRaisesRegex(ValueError, "duplicate|wrong component"):
            self.check()

    def test_appledouble_only_in_second_component_bom(self):
        (self.root / "expanded/TONE3000 Native Preview.vst3.pkg/Bom").write_text("./Library/._metadata\n")
        with self.assertRaisesRegex(ValueError, "AppleDouble"):
            self.check()

    def test_extra_top_level_component_is_rejected(self):
        extra = self.root / "expanded/extra.pkg"
        (extra / "Payload").mkdir(parents=True)
        (extra / "PackageInfo").write_text('<pkg-info version="0.0.4" install-location="/"/>')
        (extra / "Bom").write_text(".\n")
        with self.assertRaisesRegex(ValueError, "unexpected top-level component set"):
            self.check()

    def test_distribution_rejects_unrecognized_installer_directives(self):
        original = self.distribution.read_bytes()
        for tag in ("installation-check", "volume-check", "script", "domains", "background",
                    "welcome", "license", "conclusion", "options", "title", "organization"):
            with self.subTest(tag=tag), self.assertRaisesRegex(ValueError, "Distribution"):
                document = ET.fromstring(original)
                ET.SubElement(document, tag, script="false")
                ET.ElementTree(document).write(self.distribution)
                gate.check_distribution(self.distribution.parent)

    def test_distribution_validates_attributes_and_content_at_every_level(self):
        original = self.distribution.read_bytes()
        for selector in (".", "title", "organization", "options", "choices-outline",
                         "choices-outline/line", "choice", "choice/pkg-ref", "pkg-ref[@version]",
                         "pkg-ref[bundle-version]", "pkg-ref/bundle-version", "pkg-ref/bundle-version/bundle"):
            for change in ("attribute", "nested", "tail"):
                with self.subTest(selector=selector, change=change), self.assertRaisesRegex(ValueError, "Distribution"):
                    document = ET.fromstring(original)
                    item = document.find(selector)
                    if change == "attribute":
                        item.set("onConclusionScript", "false")
                    elif change == "nested":
                        ET.SubElement(item, "script")
                    elif selector == ".":
                        item.text = "installer code"
                    else:
                        item.tail = "installer code"
                    ET.ElementTree(document).write(self.distribution)
                    gate.check_distribution(self.distribution.parent)

    def test_distribution_only_supports_the_script_free_arm64_product(self):
        original = self.distribution.read_bytes()
        for selector, key, value in ((".", "minSpecVersion", "1"), ("options", "require-scripts", "true"),
                                     ("options", "hostArchitectures", "x86_64"), ("options", "customize", "never"),
                                     ("choice", "title", "Wrong product"), ("choice", "visible", "false"),
                                     ("choice", "enabled", "system.run()"), ("pkg-ref[@version]", "auth", "root"),
                                     ("pkg-ref[@version]", "installKBytes", "0"),
                                     ("pkg-ref[@version]", "updateKBytes", "1")):
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, "Distribution"):
                document = ET.fromstring(original)
                document.find(selector).set(key, value)
                ET.ElementTree(document).write(self.distribution)
                gate.check_distribution(self.distribution.parent)
        for prefix in (b'<!DOCTYPE installer-gui-script>', b'<?installer ignored?>'):
            self.distribution.write_bytes(prefix + original)
            with self.subTest(prefix=prefix), self.assertRaisesRegex(ValueError, "Distribution"):
                gate.check_distribution(self.distribution.parent)

    def test_distribution_rejects_an_unrecognized_namespace(self):
        self.distribution.write_bytes(self.distribution.read_bytes().replace(
            b"<installer-gui-script ", b'<installer-gui-script xmlns:extra="urn:extra" '))
        with self.assertRaisesRegex(ValueError, "Distribution namespace"):
            gate.check_distribution(self.distribution.parent)

    def test_package_requires_regular_files_and_the_digest_of_the_actual_copy(self):
        pkg = self.args.package
        for name in ("empty.pkg", "link.pkg", "fifo.pkg"):
            path = self.root / name
            if name == "empty.pkg":
                path.touch()
            elif name == "link.pkg":
                path.symlink_to(pkg)
            else:
                os.mkfifo(path)
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, "nonempty regular package"):
                gate.snapshot_package(path, self.root / "untrusted.pkg", self.args.package_sha256)
        with self.assertRaisesRegex(ValueError, "lowercase package SHA-256"):
            gate.snapshot_package(pkg, self.root / "bad-digest.pkg", self.args.package_sha256.upper())
        with patch.object(shutil, "copyfileobj", side_effect=lambda source, dest, **kw: dest.write(b"bad")):
            with self.assertRaisesRegex(ValueError, "package SHA-256 mismatch"):
                gate.snapshot_package(pkg, self.root / "corrupt-copy.pkg", self.args.package_sha256)

    def test_replaced_package_path_never_mixes_check_results(self):
        seen = []
        def replace_after_signature(cmd):
            if cmd[:2] == ("pkgutil", "--check-signature"):
                changed = self.root / "changed.pkg"
                changed.write_bytes(b"replaced installer")
                changed.replace(self.args.package)
            if cmd[:2] in (("pkgutil", "--check-signature"), ("xcrun", "stapler"),
                           ("pkgutil", "--expand-full")) or cmd[:4] == ("spctl", "--assess", "--type", "install"):
                package = cmd[-2] if cmd[1] == "--expand-full" else cmd[-1]
                seen.append(package)
                self.assertEqual(package.read_bytes(), b"stapled installer")
                self.assertEqual(package.stat().st_mode & 0o777, 0o400)
                self.assertEqual(package.parent.stat().st_mode & 0o077, 0)
        with self.assertRaisesRegex(ValueError, "package changed"):
            self.check(observe=replace_after_signature)
        self.assertEqual(len(seen), 4)
        self.assertEqual(len(set(seen)), 1)
        self.assertFalse(seen[0].exists())

    def test_publication_uses_the_validator_digest_even_after_replacement(self):
        self.add_release_evidence()
        self.check()
        approved = self.receipt["package_sha256"]
        self.args.package = self.root / "downloaded draft.pkg"
        self.args.package.write_bytes(b"stapled installer")
        self.args.package_sha256 = approved
        self.check()
        self.assertEqual(approved, self.receipt["package_sha256"])
        self.args.package.write_bytes(b"changed installer")
        with patch.object(gate, "run") as run, patch("builtins.print"):
            with self.assertRaisesRegex(ValueError, "package SHA-256 mismatch"):
                gate.validate(self.args)
            run.assert_not_called()

    def test_package_rejects_privileged_mode_bits_before_copy(self):
        for mode in (0o4644, 0o2644, 0o6644):
            self.args.package.chmod(mode)
            copy = self.root / f"mode-{mode:o}.pkg"
            with self.subTest(mode=mode), self.assertRaisesRegex(ValueError, "privileged"):
                gate.snapshot_package(self.args.package, copy, self.args.package_sha256)

    def test_expansion_substitutions_leave_no_receipt(self):
        self.add_pace_signature()
        argv = self.cli_args()
        for part in ("parent", "expanded", "bom", "provider", "pace", "app"):
            replaced = []
            def substitute(cmd):
                if replaced:
                    return
                if cmd[0] == "lsbom" and part in ("parent", "expanded", "bom"):
                    path = {"parent": cmd[-1].parents[2], "expanded": cmd[-1].parents[1], "bom": cmd[-1]}[part]
                elif part == "provider" and cmd[0] == "codesign" and cmd[-1].name == PROVIDER:
                    path = cmd[-1]
                elif part == "pace" and cmd[0] == gate.WRAPTOOL:
                    path = cmd[-1]
                elif part == "app" and cmd[0] == "spctl" and "execute" in cmd:
                    path = cmd[-1]
                else:
                    return
                replaced.append(path)
                parked = path.with_name(path.name + ".parked")
                self.assertFalse(parked.exists())
                path.rename(parked)
                try:
                    if parked.is_dir():
                        path.mkdir()
                        path.rmdir()
                    else:
                        path.write_bytes(b"unverified bytes")
                        path.unlink()
                finally:
                    parked.rename(path)
            with self.subTest(part=part), redirect_stdout(io.StringIO()) as output:
                with self.assertRaisesRegex(SystemExit, "FAIL:.*changed"):
                    self.check(argv=argv, observe=substitute)
                self.assertEqual(len(replaced), 1)
                self.assertEqual(output.getvalue(), "")

    def test_installer_ignores_process_selected_temp_root(self):
        self.add_release_evidence()
        override = self.root / "replaceable-parent"
        override.mkdir(mode=0o777)
        with patch.object(tempfile, "tempdir", str(override)):
            calls = self.check()
        snapshot, = [cmd[-1] for cmd in calls if cmd[:2] == ("pkgutil", "--check-signature")]
        self.assertNotIn(override, snapshot.parents)
        self.assertFalse(snapshot.exists())

    def test_restored_snapshot_ancestor_is_rejected_at_each_installer_step(self):
        for at in range(4):
            seen = []
            def substitute(cmd):
                seen.append(cmd)
                if len(seen) != at + 1:
                    return
                snapshot = cmd[-2] if cmd[1] == "--expand-full" else cmd[-1]
                directory = snapshot.parent
                parked = directory.with_suffix(".parked")
                self.assertFalse(parked.exists())
                directory.rename(parked)
                try:
                    directory.mkdir(mode=0o700)
                    snapshot.write_bytes(b"substituted while tool ran")
                    self.assertNotEqual(gate.package_sha256(snapshot), self.args.package_sha256)
                    snapshot.unlink()
                    directory.rmdir()
                finally:
                    parked.rename(directory)
            with self.subTest(at=at):
                with self.assertRaisesRegex(ValueError, "snapshot changed"):
                    self.check(observe=substitute)
                self.assertEqual(len(seen), at + 1)

    def test_installer_rejects_untrusted_or_linked_snapshot_root(self):
        linked = self.root / "linked"
        linked.symlink_to(self.root, target_is_directory=True)
        for directory in (self.root, linked):
            with self.subTest(directory=directory), patch.object(gate, "SNAPSHOT_ROOT", directory), \
                    patch.object(gate, "run") as run, redirect_stderr(io.StringIO()):
                with self.assertRaisesRegex(ValueError, "snapshot root"):
                    gate.validate(self.args)
                run.assert_not_called()

    def test_replaced_private_snapshot_rejected_before_receipt(self):
        def replace(cmd):
            if cmd[:2] == ("pkgutil", "--expand-full"):
                # The normal temporary directory can be on another volume.
                # Use the snapshot's directory so replacement stays atomic.
                replacement = cmd[-2].with_name("altered.pkg")
                replacement.write_bytes(b"alternate package")
                replacement.replace(cmd[-2])
        with self.assertRaisesRegex(ValueError, "snapshot changed"):
            self.check(observe=replace)

    def test_distribution_version_is_checked(self):
        path = self.root / "expanded/Distribution"
        path.write_text(path.read_text().replace("TONE3000 0.0.4", "TONE3000 0.0.3"))
        with self.assertRaisesRegex(ValueError, "outer Distribution title"):
            self.check()

    def test_each_component_must_be_reachable_from_its_own_choice(self):
        original = self.distribution.read_bytes()
        for change in ("missing line", "duplicate line", "missing choice", "wrong ref", "deselected"):
            with self.subTest(change=change):
                document = ET.fromstring(original)
                outline = document.find("choices-outline")
                choice = document.find("choice[@id='plugin-0-au']")
                if change == "missing line":
                    outline.remove(outline.find("line[@choice='plugin-0-au']"))
                elif change == "duplicate line":
                    ET.SubElement(outline, "line", choice="plugin-0-au")
                elif change == "missing choice":
                    document.remove(choice)
                elif change == "wrong ref":
                    choice.find("pkg-ref").set("id", "com.pulp.TONE3000.plugin-0-clap.pkg")
                else:
                    choice.set("selected", "false")
                ET.ElementTree(document).write(self.distribution)
                with self.assertRaisesRegex(ValueError, "Distribution"):
                    self.check()

    def test_only_exact_top_level_targets_are_allowed(self):
        original = self.distribution.read_bytes()
        for change in ("other/", "..%2F", "duplicate target", "extra unversioned", "choice target",
                       "missing declaration", "missing version", "inactive"):
            with self.subTest(change=change):
                document = ET.fromstring(original)
                ref = document.find("pkg-ref[@version]")
                if change == "duplicate target":
                    document.append(ref)
                elif change == "extra unversioned":
                    ET.SubElement(document, "pkg-ref", id=ref.get("id")).text = "#other/extra.pkg"
                elif change == "missing declaration":
                    document.remove(ref)
                elif change == "missing version":
                    del ref.attrib["version"]
                elif change == "inactive":
                    ref.set("active", "false")
                elif change == "choice target":
                    document.find("choice/pkg-ref").text = "#other/extra.pkg"
                else:
                    ref.text = "#" + change + ref.text[1:]
                ET.ElementTree(document).write(self.distribution)
                with self.assertRaisesRegex(ValueError, "Distribution"):
                    self.check()

    def test_package_info_rejects_directives_hidden_by_elementtree(self):
        root = self.distribution.parent
        for name, (receipt, path, pace) in gate.check_distribution(root).items():
            component = root / name
            info = component / "PackageInfo"
            original = info.read_bytes()
            for kind, xml in (
                    ("doctype", b"<!DOCTYPE pkg-info>" + original),
                    ("entity", b'<!DOCTYPE pkg-info [<!ENTITY user "root">]>' +
                     original.replace(b'auth="root"', b'auth="&user;"')),
                    ("instruction", original.replace(b"<payload ", b"<?installer ignored?><payload ")),
                    ("namespace", original.replace(b"<payload ", b'<payload xmlns:extra="urn:extra" '))):
                with self.subTest(component=name, kind=kind), self.assertRaisesRegex(ValueError, "PackageInfo"):
                    info.write_bytes(xml)
                    gate.check_package_info(component, receipt, path, pace)

    def test_package_info_declares_each_exact_bundle_once(self):
        for path in self.root.glob("expanded/*.pkg/PackageInfo"):
            original = path.read_bytes()
            for key in ("id", "path", "CFBundleVersion", "CFBundleShortVersionString", "missing", "duplicate",
                        "relocate", "update-bundle", "bundle-version", "nested", "wrong id", "relocatable"):
                with self.subTest(component=path.parent.name, key=key), self.assertRaisesRegex(ValueError, "PackageInfo"):
                    package = ET.fromstring(original)
                    item = package.find("bundle")
                    ref = package.find("bundle-version/bundle")
                    if key == "missing":
                        package.remove(item)
                    elif key == "duplicate":
                        package.append(item)
                    elif key in ("relocate", "update-bundle", "bundle-version"):
                        package.find(key).append(ref)
                    elif key == "nested":
                        package.find("payload").append(item)
                    elif key == "wrong id":
                        ref.set("id", "other")
                    elif key == "relocatable":
                        package.set(key, "true")
                    else:
                        item.set(key, "other")
                    ET.ElementTree(package).write(path)
                    self.check()
            path.write_bytes(original)

    def test_package_receipt_must_match_choice(self):
        path = self.root / "expanded/TONE3000 Native Preview.au.pkg/PackageInfo"
        path.write_text(path.read_text().replace("plugin-0-au", "plugin-0-vst3"))
        with self.assertRaisesRegex(ValueError, "component identity"):
            self.check()

    def test_productbuild_metadata_cannot_supply_or_redirect_a_target(self):
        original = self.distribution.read_bytes()
        for change in ("duplicate", "mismatched bundle", "hidden target"):
            with self.subTest(change=change):
                document = ET.fromstring(original)
                metadata = document.find("pkg-ref[bundle-version]")
                if change == "duplicate":
                    document.append(metadata)
                elif change == "mismatched bundle":
                    metadata.find("bundle-version/bundle").set("path", "Applications/Other.app")
                else:
                    metadata.find("bundle-version").tail = "#other/extra.pkg"
                ET.ElementTree(document).write(self.distribution)
                with self.assertRaisesRegex(ValueError, "Distribution metadata"):
                    self.check()

    def test_every_productbuild_metadata_record_is_required(self):
        original = self.distribution.read_bytes()
        for count in (1, 5):
            with self.subTest(removed=count):
                document = ET.fromstring(original)
                for ref in document.findall("pkg-ref[bundle-version]")[:count]:
                    document.remove(ref)
                ET.ElementTree(document).write(self.distribution)
                with self.assertRaisesRegex(ValueError, "Distribution metadata"):
                    self.check()

    def test_productbuild_metadata_must_match_the_bundle_and_version_exactly(self):
        original = self.distribution.read_bytes()
        for change in ("version attribute", "bundle attribute", "version text", "bundle text",
                       "nested element", "id", "CFBundleVersion", "CFBundleShortVersionString"):
            with self.subTest(change=change):
                document = ET.fromstring(original)
                version = document.find("pkg-ref/bundle-version")
                bundle = version.find("bundle")
                if change == "version attribute":
                    version.set("unexpected", "true")
                elif change == "bundle attribute":
                    bundle.set("unexpected", "true")
                elif change == "version text":
                    version.text = "#other.pkg"
                elif change == "bundle text":
                    bundle.text = "#other.pkg"
                elif change == "nested element":
                    ET.SubElement(bundle, "other")
                else:
                    bundle.set(change, "stale")
                ET.ElementTree(document).write(self.distribution)
                with self.assertRaisesRegex(ValueError, "Distribution metadata"):
                    self.check()

    def test_inconsistent_bom(self):
        (self.root / "expanded/TONE3000 Native Preview.vst3.pkg/Bom").write_text("./Library/other\n")
        with self.assertRaisesRegex(ValueError, "manifest and payload differ"):
            self.check()

    def test_ambiguous_record(self):
        path = self.record("AAX")
        path.write_text(path.read_text().replace('"source_git_dirty": false',
                                               '"source_git_dirty": true, "source_git_dirty": false'))
        with self.assertRaisesRegex(ValueError, "duplicate build-info"):
            self.check()

    def test_info_plist_rejects_ambiguous_xml_and_binary_keys(self):
        self.add_release_evidence()
        for contents in (self.bundles["AU"] / "Contents",
                         self.bundles["AAX"] / gate.PACE_BUNDLE / "Contents"):
            info = contents / "Info.plist"
            original = info.read_bytes()
            fields = plistlib.loads(original)
            for key in ("CFBundleVersion", "CFBundleIdentifier"):
                alias = key[:-1] + "X"
                binary = plistlib.dumps({**fields, alias: "wrong"}, fmt=plistlib.FMT_BINARY)
                duplicate = binary.replace(alias.encode(), key.encode())
                xml = original.replace(b"<dict>", b"<dict><key>" + key.encode() +
                                       b"</key><string>wrong</string>", 1)
                for data in (xml, duplicate):
                    with self.subTest(contents=contents, key=key, fmt=data[:6]):
                        self.assertEqual(data.count(key.encode()), 2)
                        info.write_bytes(data)
                        with self.assertRaisesRegex(ValueError, "Info.plist"):
                            self.check()
            info.write_bytes(plistlib.dumps(fields, fmt=plistlib.FMT_BINARY))
            self.check()

    def test_info_plist_rejects_keys_colliding_only_in_native_xml(self):
        info = self.bundles["AU"] / "Contents/Info.plist"
        keys = b"<key>A\rB</key><true/><key>A&#13;B</key><false/>"
        info.write_bytes(info.read_bytes().replace(b"<dict>", b"<dict>" + keys, 1))
        with self.assertRaisesRegex(ValueError, "Info.plist"):
            gate.read_info_plist(info)

    def test_pace_short_version_must_match_native_xml(self):
        self.add_release_evidence()
        info = self.bundles["AAX"] / gate.PACE_BUNDLE / "Contents/Info.plist"
        version = plistlib.loads(info.read_bytes())["CFBundleShortVersionString"].encode()
        package = self.root / "expanded" / f"{gate.NAME}.aax.pkg" / "PackageInfo"
        for manifest in (self.distribution, package):
            manifest.write_bytes(manifest.read_bytes().replace(version, b"A&#10;B"))
        original = info.read_bytes()
        info.write_bytes(original.replace(version, b"A\nB"))
        self.check()
        info.write_bytes(original.replace(version, b"A\rB"))
        with self.assertRaisesRegex(ValueError, "Info.plist"):
            self.check()

    def test_info_plist_comparison_preserves_nested_scalar_types(self):
        info = self.bundles["CLAP"] / "Contents/Info.plist"
        for value, other in ((True, 1), (0, False), (1, 1.0)):
            with self.subTest(value=value, other=other):
                info.write_bytes(plistlib.dumps({"items": [{"flag": value}]}))
                self.assertIs(type(gate.read_info_plist(info)["items"][0]["flag"]), type(value))
                native = plistlib.dumps({"items": [{"flag": other}]}, fmt=plistlib.FMT_BINARY)
                with patch.object(subprocess, "run", return_value=SimpleNamespace(stdout=native)):
                    with self.assertRaisesRegex(ValueError, "plistlib and plutil disagree"):
                        gate.read_info_plist(info)

    def test_info_plist_rejects_non_finite_reals_in_xml_and_binary(self):
        info = self.bundles["CLAP"] / "Contents/Info.plist"
        for encoding in (plistlib.FMT_XML, plistlib.FMT_BINARY):
            for value in (float("nan"), float("inf"), float("-inf")):
                with self.subTest(encoding=encoding, value=value):
                    data = plistlib.dumps({"value": value}, fmt=encoding)
                    info.write_bytes(data)
                    native = plistlib.dumps({"value": value}, fmt=plistlib.FMT_BINARY)
                    with patch.object(subprocess, "run", return_value=SimpleNamespace(stdout=native)):
                        with self.assertRaisesRegex(ValueError, "non-finite real"):
                            gate.read_info_plist(info)

    def test_info_plist_rejects_oversize_input_before_native_conversion(self):
        info = self.bundles["CLAP"] / "Contents/Info.plist"
        info.write_bytes(b"x" * (gate.INFO_PLIST_MAX_BYTES + 1))
        with patch.object(subprocess, "run") as convert:
            with self.assertRaisesRegex(ValueError, "exceeds"):
                gate.read_info_plist(info)
        convert.assert_not_called()

    def test_info_plist_rejects_bounded_structure_in_xml_and_binary(self):
        info = self.bundles["CLAP"] / "Contents/Info.plist"
        cases = (
            ("dictionary", {str(i): i for i in range(gate.INFO_PLIST_MAX_DICT_ENTRIES + 1)},
             "dictionary has too many entries"),
            ("array", {"items": list(range(gate.INFO_PLIST_MAX_ARRAY_LENGTH + 1))},
             "array is too long"),
        )
        for encoding in (plistlib.FMT_XML, plistlib.FMT_BINARY):
            for name, value, message in cases:
                with self.subTest(encoding=encoding, case=name):
                    data = plistlib.dumps(value, fmt=encoding)
                    info.write_bytes(data)
                    native = plistlib.dumps(value, fmt=plistlib.FMT_BINARY)
                    with patch.object(subprocess, "run", return_value=SimpleNamespace(stdout=native)):
                        with self.assertRaisesRegex(ValueError, f"(?:{message}|invalid Info\\.plist)"):
                            gate.read_info_plist(info)

        nested = value = {}
        for _ in range(gate.INFO_PLIST_MAX_DEPTH + 1):
            nested["child"] = {}
            nested = nested["child"]
        for encoding in (plistlib.FMT_XML, plistlib.FMT_BINARY):
            with self.subTest(encoding=encoding, case="depth"):
                data = plistlib.dumps(value, fmt=encoding)
                info.write_bytes(data)
                native = plistlib.dumps(value, fmt=plistlib.FMT_BINARY)
                with patch.object(subprocess, "run", return_value=SimpleNamespace(stdout=native)):
                    with self.assertRaisesRegex(ValueError, "nesting is too deep"):
                        gate.read_info_plist(info)

    def test_product_icon_must_resolve_to_the_bundled_resource(self):
        for fmt, bundle in self.bundles.items():
            info = bundle / "Contents/Info.plist"
            icon = bundle / "Contents/Resources/AppIcon.icns"
            original = info.read_bytes()
            fields = plistlib.loads(original)
            gate.check_bundle_identity(bundle, fmt)
            if fmt == "AAX":
                self.assertFalse(icon.exists())  # Pro Tools owns the TDMw icon.
                continue
            for encoding in (plistlib.FMT_XML, plistlib.FMT_BINARY):
                for value in (None, "", "Other.icns", "appicon.icns", ["AppIcon.icns"]):
                    with self.subTest(fmt=fmt, encoding=encoding, icon=value):
                        changed = dict(fields)
                        if value is None:
                            del changed["CFBundleIconFile"]
                        else:
                            changed["CFBundleIconFile"] = value
                        info.write_bytes(plistlib.dumps(changed, fmt=encoding))
                        with self.assertRaisesRegex(ValueError, "icon"):
                            gate.check_bundle_identity(bundle, fmt)
                for key in ("CFBundleIconName", "CFBundleIcons", "CFBundleIconFile-macos"):
                    with self.subTest(fmt=fmt, encoding=encoding, key=key):
                        info.write_bytes(plistlib.dumps({**fields, key: "Other"}, fmt=encoding))
                        with self.assertRaisesRegex(ValueError, "icon|qualified Info.plist"):
                            gate.check_bundle_identity(bundle, fmt)
            info.write_bytes(original)
            icon.unlink()
            with self.assertRaisesRegex(ValueError, "icon"):
                gate.check_bundle_identity(bundle, fmt)
            icon.touch()
            with self.assertRaisesRegex(ValueError, "icon"):
                gate.check_bundle_identity(bundle, fmt)

    def test_package_type_required_for_each_product_and_pace(self):
        self.add_release_evidence()
        bundles = dict(self.bundles, PACE=self.bundles["AAX"] / gate.PACE_BUNDLE)
        for fmt, bundle in bundles.items():
            check = self.check if fmt == "PACE" else partial(gate.check_bundle_identity, bundle, fmt)
            info = bundle / "Contents/Info.plist"
            original = info.read_bytes()
            fields = plistlib.loads(original)
            expected = fields.pop("CFBundlePackageType")
            for encoding in (plistlib.FMT_XML, plistlib.FMT_BINARY):
                for value in (expected, None, "ZZZZ", 42, "APPL" if expected == "BNDL" else "BNDL"):
                    with self.subTest(fmt=fmt, encoding=encoding, value=value):
                        data = fields if value is None else dict(fields, CFBundlePackageType=value)
                        info.write_bytes(plistlib.dumps(data, fmt=encoding))
                        if value == expected:
                            check()
                        else:
                            with self.assertRaisesRegex(ValueError, "package type"):
                                check()
            info.write_bytes(original)

    def test_info_plist_rejects_qualified_product_and_pace_identities(self):
        self.add_release_evidence()
        for contents in (self.bundles["AU"] / "Contents",
                         self.bundles["AAX"] / gate.PACE_BUNDLE / "Contents"):
            info = contents / "Info.plist"
            original = info.read_bytes()
            fields = plistlib.loads(original)
            for fmt in (plistlib.FMT_XML, plistlib.FMT_BINARY):
                for key in ("CFBundleIdentifier-macos", "CFBundleVersion~ipad",
                            "CFBundleShortVersionString-macos", "CFBundleExecutable-macos~ipad",
                            "CFBundlePackageType-macos"):
                    with self.subTest(contents=contents, fmt=fmt, key=key):
                        info.write_bytes(plistlib.dumps({**fields, key: "9.9.9"}, fmt=fmt))
                        with self.assertRaisesRegex(ValueError, "qualified Info.plist"):
                            self.check()
                info.write_bytes(plistlib.dumps({**fields, "CFBundleDisplayName-macos": "Test"}, fmt=fmt))
                self.check()
            info.write_bytes(original)

    def test_info_plist_rejects_case_colliding_siblings(self):
        info = self.bundles["CLAP"] / "Contents/Info.plist"
        for names in (["Info.plist", "info.plist"], ["INFO.PLIST", "Info.plist"]):
            with self.subTest(names=names), patch.object(os, "listdir", return_value=names):
                with self.assertRaisesRegex(ValueError, "Info.plist"):
                    gate.read_info_plist(info)

    def test_info_plist_rejects_invalid_xml_accepted_by_plistlib(self):
        info = self.bundles["CLAP"] / "Contents/Info.plist"
        original = info.read_bytes()
        for field in (b"<invalid/>", b"<key>Other</key><date>2025-10-21T12:34:12Zgarbage</date>"):
            with self.subTest(field=field):
                info.write_bytes(original.replace(b"</dict>", field + b"</dict>"))
                with self.assertRaisesRegex(ValueError, "Info.plist"):
                    self.check()

    def test_info_plist_requires_native_validation_of_the_same_bytes(self):
        info = self.bundles["Standalone"] / "Contents/Info.plist"
        original = info.read_bytes()
        with patch.object(subprocess, "run", side_effect=subprocess.TimeoutExpired("plutil", 5)) as convert:
            with self.assertRaisesRegex(ValueError, "Info.plist"):
                gate.read_info_plist(info)
        convert.assert_called_once_with(["/usr/bin/plutil", "-convert", "binary1", "-o", "-", "-"],
                                        input=original, capture_output=True, check=True, timeout=5)

    def test_info_plist_requires_a_literal_regular_file_in_each_bundle(self):
        for fmt, bundle in self.bundles.items():
            info = bundle / "Contents/Info.plist"
            moved = info.rename(info.with_name("info-original.plist"))
            for kind in ("missing", "symlink", "case"):
                if kind == "symlink":
                    info.symlink_to(moved.name)
                if kind == "case":
                    moved.rename(info.with_name("info.plist"))
                with self.subTest(fmt=fmt, kind=kind), self.assertRaisesRegex(ValueError, "Info.plist"):
                    gate.check_bundle_identity(bundle, fmt)
                if kind == "symlink":
                    info.unlink()

    def test_executable_header_must_match_format_and_arm64(self):
        binary = self.bundles["Standalone"] / "Contents/MacOS" / gate.NAME
        original = binary.read_bytes()
        for case, header in (("short", original[:20]), ("x86", original[:4] + b"\x07" + original[5:]),
                             ("bundle", original[:12] + b"\x08" + original[13:]),
                             ("unaligned", original[:20] + struct.pack("<I", 23) + original[24:]),
                             ("truncated", original[:36])):
            with self.subTest(case=case), self.assertRaisesRegex(ValueError, "arm64"):
                binary.write_bytes(header)
                self.check()

    def test_main_load_commands_must_exactly_fill_the_declared_region(self):
        for fmt, bundle in self.bundles.items():
            binary = bundle / "Contents/MacOS" / gate.NAME
            original = binary.read_bytes()
            for case, count, lengths in (("zero", 1, (0,)), ("short", 1, (7,)), ("unaligned", 1, (9,)),
                                         ("overrun", 1, (32,)), ("trailing", 1, (16,)),
                                         ("missing second", 2, (24,)), ("second overrun", 2, (8, 24)),
                                         ("unaligned pair", 2, (9, 15))):
                image = bytearray(original)
                struct.pack_into("<I", image, 16, count)
                pos = 32
                for length in lengths:
                    struct.pack_into("<II", image, pos, 0x1b, length)
                    pos += length
                with self.subTest(fmt=fmt, case=case), self.assertRaisesRegex(ValueError, "arm64"):
                    binary.write_bytes(image)
                    gate.check_bundle_identity(bundle, fmt)

    def test_binary_marker(self):
        provider = self.bundles["CLAP"] / "Contents/MacOS/provider.dylib"
        for marker in ("PULP_PARTIAL_RENDERING_DEBUG", "PULP_TRACING_COMPILED_IN__DO_NOT_SHIP",
                       "PULP_RELOAD_DEV_WATCHER_ACTIVE"):
            with self.subTest(marker=marker):
                provider.write_bytes(b"\x00\xff" + marker.encode() + b"\x00")
                with self.assertRaisesRegex(ValueError, "forbidden marker " + marker):
                    self.check()

    def test_wrong_provenance_in_one_bundle(self):
        path = self.record("AAX")
        original = path.read_text()
        for field, value in (("source_git_sha", "3" * 40), ("source_git_dirty", True),
                             ("source_git_dirty", 0), ("version", "0.0.3"), ("format", "AU")):
            with self.subTest(field=field, value=value), self.assertRaisesRegex(ValueError, "product provenance"):
                info = json.loads(original)
                info["product"][field] = value
                info["unrelated"] = self.args.source
                path.write_text(json.dumps(info))
                self.check()

    def test_dirty_runtime(self):
        path = self.record("AU")
        info = json.loads(path.read_text())
        info["runtime_pins"]["pulp"]["source_git_dirty"] = True
        path.write_text(json.dumps(info))
        with self.assertRaisesRegex(ValueError, "SDK/Vellum provenance"):
            self.check()

    def test_unapproved_sdk_or_vellum_archive_is_rejected(self):
        path = self.record("AU")
        original = path.read_text()
        for field, value in (("archive_sha256", "5" * 64),
                             ("vellum_version", "0.2.12"),
                             ("vellum_archive_sha256", "6" * 64)):
            with self.subTest(field=field), self.assertRaisesRegex(ValueError, "SDK/Vellum provenance"):
                info = json.loads(original)
                info["pulp_sdk"][field] = value
                path.write_text(json.dumps(info))
                self.check()
        path.write_text(original)

    def test_altered_archive_fails_even_when_all_five_records_match_approved_hash(self):
        for archive, name in ((self.args.sdk_archive, "Pulp"), (self.args.vellum_archive, "Vellum")):
            original = archive.read_bytes()
            archive.write_bytes(original + b"tampered")
            with self.subTest(archive=name), self.assertRaisesRegex(ValueError, name + ".*SHA-256"):
                self.check()
            archive.write_bytes(original)

    def test_empty_or_missing_archive_is_rejected(self):
        self.args.sdk_archive.write_bytes(b"")
        self.args.sdk_archive_sha256 = hashlib.sha256(b"").hexdigest()
        self.pin_fixture()
        with self.assertRaisesRegex(ValueError, "Pulp.*archive.*nonempty"):
            self.check()
        self.args.sdk_archive.unlink()
        with self.assertRaisesRegex(ValueError, "Pulp.*archive.*nonempty"):
            self.check()

    def test_changed_archive_and_updated_pin_cannot_reuse_old_build_info(self):
        self.pack_vellum([PROVIDER, "other.dylib"])
        self.args.vellum_archive_sha256 = hashlib.sha256(self.args.vellum_archive.read_bytes()).hexdigest()
        self.pin_fixture()
        with self.assertRaisesRegex(ValueError, "SDK/Vellum provenance"):
            self.check()

    def test_missing_archive_identity_is_rejected(self):
        path = self.record("AU")
        info = json.loads(path.read_text())
        del info["pulp_sdk"]["vellum_archive_sha256"]
        path.write_text(json.dumps(info))
        with self.assertRaisesRegex((ValueError, KeyError), "SDK/Vellum provenance|vellum_archive_sha256"):
            self.check()

    def test_sdk_library_markers_rejected_before_package_checks(self):
        for name, marker in (("lib/libpulp-format-core.a", b"PULP_RELOAD_DEV_WATCHER_ACTIVE"),
                             ("lib/libpulp-gpu-audio.a", b"watcher_loop"),
                             ("share/pulp/vellum-sdk/0.2.13/sdk/lib/" + PROVIDER, b"execAsync"),
                             ("external/unused.O", b"PULP_RELOAD_LOGIC_PATH"),
                             ("lib/another.so", b"PERFETTO_TRACK_EVENT")):
            with self.subTest(name=name):
                previous = self.sdk_libraries.copy()
                self.sdk_libraries[name] = b"!<arch>\n" + b"x" * (1024 * 1024 - 9) + marker
                self.pack_sdk()
                with self.assertRaisesRegex(ValueError, "forbidden marker " + marker.decode()):
                    gate.verify_archives(self.args)
                self.sdk_libraries = previous

    def test_sdk_archive_requires_unique_canonical_libraries(self):
        core = "lib/libpulp-format-core.a"
        for path in ("lib/./libpulp-format-core.a", "other/../lib/libpulp-format-core.a",
                     core.upper(), "lib/empty.a", None):
            with self.subTest(path=path):
                previous = self.sdk_libraries.copy()
                if path is None:
                    del self.sdk_libraries[core]
                else:
                    self.sdk_libraries[path] = b"" if path == "lib/empty.a" else b"duplicate"
                self.pack_sdk()
                with self.assertRaisesRegex(ValueError, "Pulp SDK (member|librar)"):
                    gate.verify_archives(self.args)
                self.sdk_libraries = previous

    def test_required_sdk_library_must_be_a_static_archive(self):
        for body in (b"!<arch>\n", b"!<thin>\n" + bytes(100), b"plain text" * 20):
            self.sdk_libraries["lib/libpulp-gpu-audio.a"] = body
            self.pack_sdk()
            with self.assertRaisesRegex(ValueError, "invalid Pulp SDK library"):
                gate.verify_archives(self.args)

    def test_malformed_or_concatenated_sdk_archive_is_rejected_even_when_pinned(self):
        data = self.args.sdk_archive.read_bytes()
        for bad in (b"plain text", data[:-8], data + data):
            with self.subTest(length=len(bad)):
                self.args.sdk_archive.write_bytes(bad)
                self.args.sdk_archive_sha256 = hashlib.sha256(bad).hexdigest()
                self.pin_fixture()
                with self.assertRaises((ValueError, tarfile.TarError, EOFError, OSError)):
                    gate.verify_archives(self.args)

    def test_sdk_scan_uses_the_pulp_snapshot_that_was_hashed(self):
        self.add_release_evidence()
        verify = gate.verified_archive_sha256

        def replace_after_hashing(name, path, *args):
            digest = verify(name, path, *args)
            if path == self.args.sdk_archive:
                path.write_bytes(b"changed after hashing")
            return digest

        with patch.object(gate, "verified_archive_sha256", side_effect=replace_after_hashing):
            self.check()

    def test_held_versions_fail_even_if_every_record_agrees(self):
        for sdk, vellum, reason in (
                ("1.311.0", "0.2.13", "held Pulp SDK"),
                ("1.312.0", "0.2.12", "held Pulp SDK"),
                ("1.313.0", "0.2.13", "held Pulp SDK"),
                ("1.314.0", "0.2.13", "held Pulp SDK"),
                ("1.314.1", "0.2.13", "held Pulp SDK"),
                ("1.315.0", "0.2.13", "held Pulp SDK"),
                ("1.316.0", "0.2.13", "held Pulp SDK"),
                ("1.317.0", "0.2.13", "held Pulp SDK"),
                ("1.318.0", "0.2.13", "held Pulp SDK"),
                ("1.319.0", "0.2.13", "held Pulp SDK"),
                ("1.320.0", "0.2.13", "held Pulp SDK"),
                ("01.0311.0", "0.2.13", "held Pulp SDK"),
                ("9.9.9", "0.2.12", "held Vellum"),
                ("9.9.9", "0.02.012", "held Vellum")):
            with self.subTest(sdk=sdk, vellum=vellum):
                self.args.sdk = sdk
                self.args.vellum_version = vellum
                for fmt in self.bundles:
                    path = self.record(fmt)
                    info = json.loads(path.read_text())
                    info["pulp_sdk"].update(version=sdk, vellum_version=vellum)
                    info["runtime_pins"]["pulp"]["sdk_version"] = sdk
                    path.write_text(json.dumps(info))
                with self.assertRaisesRegex(ValueError, reason):
                    self.check()

    def test_held_sdk_digest_is_rejected_even_if_relabelled(self):
        for digest in (
                "6c792063343954555111e64afd88d8c7199a11a7bbfe3447460746793eea7532",
                "e299ed1b8829f69ea34f3f18d14bd980b9c23766cda57e0ee2626822092c5ad9",
                "c04dbae12f9f8ef961101a8835a930eb056aee3ef7b924d7a1242ff79c8d9d2e",
                "a49b7645b0ebf109bb6705f8f8c0464b12b09167841e4f5a80410cbd5f62ed50",
                "7c5a5f2c3a2ff05ebe037586f76ac967ba5624e168456e5e8f1df4ea12ca3fdc",
                "1e0cb1621e52b3e331ce1e138ed558a8c07481e582a589500b1a8dfb5280a406",
                "b5ec0380491de70abaebb54f9d39ad5b7c513cead557977d84467c77858830be",
                "345f6f49787806f93ee887b339220e9322266afdf10b85db0eda626fcca10fac",
                "fed648cea434423c072c1001e3a9b9f7bb7e38090e9ddc46fe4007a3ad9ec9a5"):
            with self.subTest(digest=digest):
                self.args.sdk_archive_sha256 = digest
                with self.assertRaisesRegex(ValueError, "held Pulp SDK archive"):
                    gate.verify_archives(self.args)

    def test_held_archive_rejected_under_an_allowed_version(self):
        digest = self.args.sdk_archive_sha256
        self.assertEqual(gate.verify_archives(self.args)[0], digest)
        with patch.object(gate, "HELD_SDK_ARCHIVE_SHA256", frozenset({digest})):
            with self.assertRaisesRegex(ValueError, "held Pulp SDK archive"):
                gate.verify_archives(self.args)

    def test_pace_verification_failure_stops_release(self):
        self.add_pace_signature()
        with self.assertRaises(subprocess.CalledProcessError):
            self.check(fail=gate.WRAPTOOL)

    def test_failed_verification_stops_release(self):
        for tool in ("pkgutil", "lsbom", "codesign", "xcrun", "spctl"):
            with self.subTest(tool=tool), self.assertRaises(subprocess.CalledProcessError):
                self.check(fail=tool)

    def set_fixture_release_version(self, version):
        shipped = patch.object(gate, "A2_ON_CPU", A2_ON_CPU)
        shipped.start()
        self.addCleanup(shipped.stop)
        self.args.release_version = version
        self.distribution.write_bytes(self.distribution.read_bytes().replace(b"0.0.4", version.encode()))
        for fmt, bundle in self.bundles.items():
            info_path = bundle / "Contents/Info.plist"
            info = plistlib.loads(info_path.read_bytes())
            info.update(CFBundleVersion=version, CFBundleShortVersionString=version)
            info_path.write_bytes(plistlib.dumps(info))
            build_info = json.loads(self.record(fmt).read_text())
            build_info["product"]["version"] = version
            self.record(fmt).write_text(json.dumps(build_info))
            suffix = "app" if fmt == "Standalone" else fmt.lower()
            package = self.root / "expanded" / f"{gate.NAME}.{suffix}.pkg" / "PackageInfo"
            package.write_bytes(package.read_bytes().replace(b"0.0.4", version.encode()))

    def test_preview_retail_receipt_both_interfaces(self):
        self.set_fixture_release_version("0.0.5")
        pins = preview_fixture(self, self.args, [self.record(fmt).parent for fmt in self.bundles])
        self.add_pace_signature()
        with self.successor_sdk_approval(), redirect_stdout(io.StringIO()) as output:
            calls = self.check()
            self.check(argv=self.cli_args())
        self.assertEqual(json.loads(output.getvalue()), self.receipt)
        self.assertEqual(self.receipt.get("release_class"), "preview")
        self.assertEqual(self.receipt.get("preview_records"), pins)
        self.assertEqual(self.receipt.get("preview_manifest_sha256"), self.args.preview_manifest_sha256)
        self.assertFalse(any(key.startswith("a2_") for key in self.receipt))
        self.assertEqual(set(self.receipt["bundle_sha256_by_format"]), set(gate.BUNDLES.values()))
        self.assertIn(("pkgutil", "--check-signature"), [c[:2] for c in calls])
        self.assertIn(("xcrun", "stapler", "validate"), [c[:3] for c in calls])
        for kind in ("install", "execute"):
            self.assertIn(("spctl", "--assess", "--type", kind), [c[:4] for c in calls])
        self.assertEqual(11, sum(c[:2] == ("codesign", "--verify") for c in calls))
        self.assertEqual(1, sum(c[:2] == (gate.WRAPTOOL, "verify") for c in calls))

    def test_preview_never_inferred_or_available_for_legacy(self):
        self.args.release_class = "preview"
        with self.assertRaisesRegex(ValueError, "only available"):
            self.check()
        self.set_fixture_release_version("0.0.5")
        self.add_pace_signature()
        del self.args.release_class
        with self.successor_sdk_approval():
            for options in ([], ["--release-class", "strict"]):
                with self.assertRaisesRegex(SystemExit, "pinned A2 calibration"):
                    self.check(argv=self.cli_args() + options)
            for pair in (["--release-class", "strict"], ["--release-version", "0.0.4"]):
                with self.assertRaises(SystemExit) as error:
                    self.check(argv=pair + self.cli_args() + ["--release-class=preview"])
                self.assertEqual(error.exception.code, 2)

    def test_preview_rejects_calibration_and_inspection(self):
        self.set_fixture_release_version("0.0.5")
        self.args.release_class = "preview"
        self.add_release_evidence()
        with self.successor_sdk_approval():
            with self.assertRaisesRegex(ValueError, "cannot carry calibrated"):
                self.check()
            with self.assertRaisesRegex(ValueError, "full installer"):
                self.check(inspect_only=True)

    def test_preview_requires_all_signatures_staple_gatekeeper_and_identity(self):
        self.set_fixture_release_version("0.0.5")
        preview_fixture(self, self.args, [self.record(fmt).parent for fmt in self.bundles], full=True)
        with self.successor_sdk_approval():
            with self.assertRaisesRegex(ValueError, "retail Pro Tools"):
                self.check()
            self.add_pace_signature()
            for tool in ("pkgutil", "xcrun", "spctl", "codesign", gate.WRAPTOOL):
                with self.subTest(tool=tool), self.assertRaises(subprocess.CalledProcessError):
                    self.check(fail=tool)
            with self.assertRaisesRegex(ValueError, "sign-only"):
                self.check(vendor_response="The binary was wrapped.")
            path = self.record("VST3")
            record = json.loads(path.read_bytes())
            record["product"]["version"] = "0.0.4"
            path.write_text(json.dumps(record))
            with self.assertRaisesRegex(ValueError, "provenance"):
                self.check()

    def test_preview_records_in_every_installed_bundle(self):
        self.set_fixture_release_version("0.0.5")
        self.add_pace_signature()
        pins = preview_fixture(self, self.args, [self.record(fmt).parent for fmt in self.bundles], full=True)
        with self.successor_sdk_approval():
            self.check()
            self.assertEqual(self.receipt["preview_records"], pins)
            for fmt in self.bundles:
                directory = self.record(fmt).parent / "A2Calibration"
                target = directory / "Mac17,7-26C62-full.json"
                data = target.read_bytes()
                target.write_bytes(b"x" + data[1:])
                with self.subTest(fmt=fmt), self.assertRaisesRegex(ValueError, "preview record SHA"):
                    self.check()
                target.unlink()
                with self.subTest(fmt=fmt), self.assertRaisesRegex(ValueError, "preview requires exactly"):
                    self.check()
                target.write_bytes(data)
            binary = self.bundles["AU"] / "Contents/MacOS" / gate.NAME
            with binary.open("ab") as output:
                output.write(b"__t3k_a2_timing")
            with self.assertRaisesRegex(ValueError, "timing approval"):
                self.check()

    def test_preview_installer_refuses_nonrelease_images_in_each_format(self):
        self.set_fixture_release_version("0.0.5")
        self.add_pace_signature()
        preview_fixture(self, self.args, [self.record(fmt).parent for fmt in self.bundles])
        with self.successor_sdk_approval():
            self.check()
            for fmt, bundle in self.bundles.items():
                binary = bundle / "Contents/MacOS" / gate.NAME
                clean = binary.read_bytes()
                for invalid, message in (
                        (clean + b"0.0.5 preview test\0", "private preview test label"),
                        (clean + b"T3K-A2-STRICT-CALIBRATION-v1\0", "compiled A2 calibration"),
                        (clean.replace(b"__t3k_a2_preview", b"__other_section\0"), "linked A2 preview")):
                    binary.write_bytes(invalid)
                    with self.subTest(fmt=fmt, message=message), self.assertRaisesRegex(ValueError, message):
                        self.check()
                    binary.write_bytes(clean)

    def test_preview_identity_is_unique_mapped_and_exact(self):
        preview_fixture(self, self.args, [])
        binary = self.bundles["CLAP"] / "Contents/MacOS" / gate.NAME
        image = binary.read_bytes()
        payload = preview_payload(self.args)
        digest = self.args.preview_manifest_sha256
        gate.check_uncalibrated_executable(binary, preview_manifest_sha256=digest)
        for defect, bad in (
                ("absent", arm64_macho()),
                ("appended", arm64_macho(suffix=payload)),
                ("duplicate", image + payload),
                ("manifest", image.replace(digest.encode(), b"a" * 64)),
                ("provider", image.replace(b"2c1717bf17ee", b"2c1717bf17ef")),
                ("SDK", image.replace(b"1.333.0", b"1.333.1")),
                ("schema", image.replace(b"records.v1", b"records.v2")),
                ("terminator", image[:-1] + b"x"),
                ("segment", image.replace(b"__DATA_CONST", b"__DATA_OTHER")),
                ("unmapped", image[:32 + 72 + 32] + bytes(8) + image[32 + 72 + 40:])):
            binary.write_bytes(bad)
            with self.subTest(defect=defect), self.assertRaisesRegex(ValueError, "linked A2 preview"):
                gate.check_uncalibrated_executable(binary, preview_manifest_sha256=digest)

    def test_preview_manifest_is_independent_and_closed(self):
        self.set_fixture_release_version("0.0.5")
        args = self.args
        pins = preview_fixture(self, args, [])
        self.assertEqual(preview_records.manifest(args, True), pins)
        with self.assertRaisesRegex(ValueError, "strict releases"):
            preview_records.manifest(args, False)
        obj = json.loads(args.preview_manifest.read_bytes())
        rows = obj["records"]
        args.preview_manifest_sha256 = "0" * 64
        with self.assertRaisesRegex(ValueError, "SHA-256"):
            preview_records.manifest(args, True)
        bad = [dict(obj, schema="other"), dict(obj, sdk_version="1.332.0"), dict(obj, provider_build="stale"),
               dict(obj, qualified=True), dict(obj, records=rows[:-1]), dict(obj, records=rows+[rows[0]]),
               dict(obj, records=[rows[1], *rows[1:]])]
        for delta in (dict(filename="../fake"), dict(sha256="1" * 64), dict(qualified=True)):
            bad.append(dict(obj, records=[dict(rows[0], **delta), *rows[1:]]))
        for raw in [json.dumps(item) for item in bad] + ['{"schema":"fake",' + json.dumps(obj)[1:]]:
            args.preview_manifest.write_text(raw)
            args.preview_manifest_sha256 = hashlib.sha256(args.preview_manifest.read_bytes()).hexdigest()
            with self.subTest(raw=raw), self.assertRaises(ValueError):
                preview_records.manifest(args, True)

    def test_preview_rejects_extra_and_linked_files(self):
        root = self.root.resolve()
        pins = preview_fixture(self, self.args, [root])
        folder = root / "A2Calibration"
        path = folder / next(iter(pins))
        extra = folder / "extra"
        extra.write_bytes(b"x")
        with self.assertRaises(ValueError):
            preview_records.check_files(root, pins)
        extra.unlink()
        external = root / "external"
        path.rename(external)
        for link in (os.symlink, os.link):
            link(external, path)
            with self.assertRaises(ValueError):
                preview_records.check_files(root, pins)
            path.unlink()

    def test_strict_distribution_installer_refuses_private_images(self):
        self.set_fixture_release_version("0.0.5")
        self.args.release_class = "strict"
        self.add_release_evidence()
        with self.successor_sdk_approval():
            self.check()
            for fmt, bundle in self.bundles.items():
                binary = bundle / "Contents/MacOS" / gate.NAME
                clean = binary.read_bytes()
                binary.write_bytes(clean + b"0.0.5 preview test\0")
                with self.subTest(fmt=fmt), self.assertRaisesRegex(ValueError, "private preview test label"):
                    self.check()
                binary.write_bytes(clean)

    def test_v005_checks_all_five_formats_with_one_expected_version(self):
        self.set_fixture_release_version("0.0.5")
        self.add_release_evidence()
        with self.successor_sdk_approval(), redirect_stdout(io.StringIO()) as output:
            self.check(argv=self.cli_args())
            self.check()
        self.assertEqual(json.loads(output.getvalue()), self.receipt)
        self.assertEqual(self.receipt["version"], "0.0.5")
        self.assertEqual(set(self.receipt["bundle_sha256_by_format"]), set(gate.BUNDLES.values()))
        self.assertEqual({k: v for k, v in self.receipt.items() if k.startswith("a2_")}, {
            "a2_release_pair": [LITE, FULL],
            "a2_calibration_receipt_sha256": self.args.a2_calibration_receipt_sha256,
            "a2_timing_manifest_sha256": self.args.a2_timing_manifest_sha256,
        })

    def test_v005_rejects_a_mixed_build_info_version_in_each_format(self):
        self.set_fixture_release_version("0.0.5")
        self.add_release_evidence()
        with self.successor_sdk_approval():
            for fmt in self.bundles:
                path = self.record(fmt)
                original = path.read_text()
                info = json.loads(original)
                info["product"]["version"] = "0.0.4"
                path.write_text(json.dumps(info))
                with self.subTest(fmt=fmt), self.assertRaisesRegex(ValueError, "product provenance"):
                    self.check()
                path.write_text(original)

    def test_v005_rejects_incomplete_gpu_inputs(self):
        self.set_fixture_release_version("0.0.5")
        self.add_pace_signature()
        with self.successor_sdk_approval(), self.assertRaisesRegex(
                ValueError, "pinned A2 calibration.*timing"):
            self.check()

    def test_v005_rejects_incomplete_or_unordered_release_pair(self):
        self.set_fixture_release_version("0.0.5")
        self.add_release_evidence()
        with self.successor_sdk_approval():
            for pair in ([LITE], [FULL, LITE], [LITE, LITE],
                         ["Mac9,6-25A100a-lite.json", "Mac9,6-25A100a-full.json"]):
                with self.subTest(pair=pair), patch.object(gate.timing_gate, "release_pair", return_value=pair), \
                        self.assertRaisesRegex(ValueError, "supported A2 Lite/Full pair"):
                    self.check()

    def test_v005_failed_cell_is_inspection_only(self):
        self.set_fixture_release_version("0.0.5")
        with self.successor_sdk_approval():
            self.assert_inspection_only((MODEL, OS_BUILD, "full"))

    def test_v005_unmeasured_worker_is_inspection_only(self):
        self.set_fixture_release_version("0.0.5")
        with self.successor_sdk_approval():
            self.assert_excluded_worker_blocks_release(0, 48000, 64)

    def test_v005_requires_independent_timing_pin(self):
        self.set_fixture_release_version("0.0.5")
        self.add_release_evidence()
        del self.args.a2_timing_manifest_sha256
        with self.successor_sdk_approval(), self.assertRaisesRegex(ValueError, "independently approved timing"):
            self.check()

    def test_v005_cannot_reuse_the_v004_fixture_approval(self):
        self.set_fixture_release_version("0.0.5")
        with self.assertRaisesRegex(ValueError, "approved SDK pin for installer 0.0.5"):
            self.check()

    def test_unknown_release_version_is_rejected(self):
        with self.assertRaisesRegex(ValueError, "unsupported installer release version"):
            gate.expected_release_version(SimpleNamespace(release_version="0.0.6"))
        error = io.StringIO()
        with redirect_stderr(error), self.assertRaises(SystemExit) as raised:
            gate.main([str(self.args.package), "--release-version", "0.0.6"])
        self.assertEqual(raised.exception.code, 2)
        self.assertIn("invalid choice", error.getvalue())


# An installer fixture writes all five bundles. Give every exclusion its
# own fresh workspace and run both release rejection and full inspection.
for tier_index, tier in enumerate(("lite", "full")):
    for rate in (44100, 48000, 96000):
        for block in (32, 64, 128):
            setattr(InstallerChecks, f"test_excluded_worker_{tier}_{rate}_{block}",
                    partialmethod(InstallerChecks.assert_excluded_worker_blocks_release, tier_index, rate, block))


if __name__ == "__main__":
    unittest.main()
