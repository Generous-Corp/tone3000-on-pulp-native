"""Synthetic mechanical checks only. No host observations or signing."""
from contextlib import redirect_stdout
from copy import deepcopy
from datetime import datetime, timedelta, timezone
from functools import partial
import hashlib
from itertools import product
import importlib.util
import io
import json
import os
from pathlib import Path
import plistlib
import re
import struct
import sys
import tempfile
from types import SimpleNamespace
import unittest
import zlib
from unittest import mock
import wave

import validate_v004 as installer
import verify_live_host_receipt as gate
from live_media import is_image, is_recording
from live_tiers import CPU_RELEASE_STATUS
import verify_v004_publication as publication
import stage_a2_calibration
from test_validate_v004 import CalibrationFixture, calibration_targets
from live_receipt_schema import A1_MODEL_SHA256, A1_PDC, STRICT_OBSERVATIONS

PREPARE = Path(__file__).resolve().parents[2] / "native/tools/prepare-live-host-verification.py"
SPEC = importlib.util.spec_from_file_location("prepare_live_host_verification", PREPARE)
prepare = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(prepare)
NAM_TEST = Path(__file__).resolve().parents[2] / "native/tools/test_a2_nam_identity.py"
NAM_SPEC = importlib.util.spec_from_file_location("test_a2_nam_identity", NAM_TEST)
nam_fixture = importlib.util.module_from_spec(NAM_SPEC)
NAM_SPEC.loader.exec_module(nam_fixture)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def save(path, value):
    path.write_text(json.dumps(value))
    return digest(path)


def png(name):
    """A whole one-pixel image that differs by name."""
    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 1, 1, 8, 0, 0, 0, 0))
            + chunk(b"tEXt", b"name\0" + name.encode()) + chunk(b"IDAT", zlib.compress(b"\0\0"))
            + chunk(b"IEND", b""))


def wav(name):
    """A whole mono recording whose samples differ by name."""
    samples = name.encode() + bytes(len(name) % 2)
    body = (b"WAVE" + b"fmt " + struct.pack("<IHHIIHH", 16, 1, 1, 48000, 96000, 2, 16)
            + b"data" + struct.pack("<I", len(samples)) + samples)
    return b"RIFF" + struct.pack("<I", len(body)) + body


class LiveReceipt(CalibrationFixture, unittest.TestCase):
    A2_PAIR = ["Mac17,7-26C62-lite.json", "Mac17,7-26C62-full.json"]

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.now = datetime.now(timezone.utc).isoformat().replace("+00:00", "Z")
        self.approval = dict(schema="tone3000.installer-validation.v2", version="0.0.4",
                             pace_verified_aax_sha256="1" * 64, pace_verified=True, copy_protected=False,
                             bundle_sha256_by_format={fmt: "1" * 64 for fmt in gate.HOSTS},
                             team="A" * 10, package_sha256="a" * 64, package_size=1000,
                             source="c" * 40, sdk="9.9.9", pulp="d" * 40, sdk_archive_sha256="e" * 64,
                             vellum_version="0.2.13", vellum_archive_sha256="f" * 64)
        pin = installer.ReleaseSDK("9.9.9", "d" * 40, "e" * 64, "0.2.13", "f" * 64)
        approval = mock.patch.object(installer, "APPROVED_SDK", pin)
        approval.start()
        self.addCleanup(approval.stop)
        reviewed = mock.patch.dict(stage_a2_calibration.RELEASE_A2_PAIRS, {"0.0.4": ("Mac17,7-26C62-lite.json", "Mac17,7-26C62-full.json")})
        reviewed.start()
        self.addCleanup(reviewed.stop)
        self.approval_path = self.root / "approved.json"
        self.pin = save(self.approval_path, self.approval)
        self.approved = gate.read_installer(self.approval_path, self.pin)
        self.fixture = self.root / "input.wav"
        with wave.open(str(self.fixture), "wb") as audio:
            audio.setparams((2, 2, 48000, 64, "NONE", ""))
            audio.writeframes(bytes(256))
        pin = digest(self.fixture)
        for patch in (
                mock.patch.object(gate, "INSTALLED", {fmt: self.root / path.name
                                                     for fmt, path in gate.INSTALLED.items()}),
                mock.patch.object(gate, "PINNED_FIXTURE_SHA256", pin),
                mock.patch.object(prepare, "validate_fixture", partial(prepare.validate_fixture, expected_sha256=pin)),
                mock.patch.object(prepare, "codesign_identity",
                                  return_value="Developer ID Application: Synthetic (AAAAAAAAAA)")):
            patch.start()
            self.addCleanup(patch.stop)
        self.hosts = {}
        for host in ("reaper", "logic", "pro_tools"):
            app = self.root / (host + ".app")
            (app / "Contents").mkdir(parents=True)
            (app / "Contents/Info.plist").write_bytes(plistlib.dumps({
                "CFBundleIdentifier": gate.HOST_IDS[host], "CFBundleShortVersionString": "7.86",
                "CFBundleVersion": "7.86.1"}))
            self.hosts[host] = app
        self.manifest = self.inventory("VST3")
        self.bundle = Path(self.manifest["plugin"]["path"])
        self.module = self.bundle / "Contents/MacOS" / installer.NAME
        self.receipt = self.observation(self.manifest, 48000, 128, 1)
        self.approval["bundle_sha256_by_format"]["VST3"] = self.manifest["plugin"]["sha256"]
        self.pin = save(self.approval_path, self.approval)
        self.approved = gate.read_installer(self.approval_path, self.pin)
        nam = {"architecture": "SlimmableContainer", "version": "0.7.0", "sample_rate": 48000,
               "weights": [], "config": {"submodels": [
                   {"max_value": 0.5, "model": nam_fixture.make_child(3)},
                   {"max_value": 1.0, "model": nam_fixture.make_child(8)}]}}
        self.a2_nam_path = self.root / "TONE3000-A2.nam"
        self.a2_nam_path.write_text(json.dumps(nam, separators=(",", ":")))
        self.a2_nam_sha256 = digest(self.a2_nam_path)
        nam_ids = {}
        for tier, index in (("A2Lite", 0), ("A2Full", 1)):
            identity = gate.selected_model_identity(self.a2_nam_path.read_bytes(),
                                                    expected_sha256=self.a2_nam_sha256,
                                                    expected_child_index=index,
                                                    expected_tier=tier.removeprefix("A2"))
            nam_ids[tier] = identity.model_id
        model_ids = mock.patch.object(gate, "A2_MODEL_IDS", nam_ids)
        model_ids.start()
        self.addCleanup(model_ids.stop)
        nam_pin = mock.patch.object(gate, "A2_MODEL_SHA256", self.a2_nam_sha256)
        nam_pin.start()
        self.addCleanup(nam_pin.stop)

    def inventory(self, fmt, *, version=installer.VERSION):
        """Produce a real preparation manifest for a synthetic signed-payload layout."""
        bundle = gate.INSTALLED[fmt]
        contents = bundle / "Contents"
        (contents / "MacOS").mkdir(parents=True)
        (contents / "Resources").mkdir()
        module = contents / "MacOS" / installer.NAME
        module.write_bytes(b"synthetic module " + fmt.encode())
        module.chmod(0o755)
        icon = {}
        if fmt != "AAX":
            icon["CFBundleIconFile"] = "AppIcon.icns"
            (contents / "Resources/AppIcon.icns").write_bytes(b"synthetic icon")
        (contents / "Info.plist").write_bytes(plistlib.dumps({
            **icon, "CFBundleExecutable": installer.NAME, "CFBundleIdentifier": installer.bundle_identifier(fmt),
            "CFBundlePackageType": installer.PACKAGE_TYPES[fmt], "CFBundleVersion": version,
            "CFBundleShortVersionString": version}))
        a = self.approved
        save(contents / "Resources/pulp-build-info.json", {
            "schema": "pulp.build-info.v1", "build": {"type": "Release", "archs": ["arm64"],
                                                        "min_os": {"platform": "macos", "version": "13.4"}},
            "product": dict(name=installer.NAME, target="Tone3000Native", bundle_id=installer.BUNDLE_ID, format=fmt,
                            version=version, source_git_sha=a.source, source_git_dirty=False),
            "pulp_sdk": dict(version=a.sdk, provenance_kind="release", source_git_sha=a.pulp,
                             archive_sha256=a.sdk_archive_sha256, vellum_version=a.vellum_version,
                             vellum_archive_sha256=a.vellum_archive_sha256),
            "runtime_pins": {"pulp": dict(sdk_version=a.sdk, source_git_sha=a.pulp,
                                           source_git_dirty=False, build_type="Release")},
        })
        args = SimpleNamespace(plugin=bundle, fixture=self.fixture, logic_path=self.hosts["logic"],
                               reaper_path=self.hosts["reaper"], pro_tools_path=self.hosts["pro_tools"],
                               source_commit=a.source, pulp_version=a.sdk, pulp_source_commit=a.pulp,
                               pulp_sdk_archive_sha256=a.sdk_archive_sha256, vellum_version=a.vellum_version,
                               vellum_archive_sha256=a.vellum_archive_sha256)
        return prepare.inventory(args, fmt, {"--fixture": (0, 0, digest(self.fixture)),
                                             "--plugin": (0, 0, gate.bundle_sha256(bundle))})

    def observation(self, manifest, rate, block, instances):
        plugin = manifest["plugin"]
        host = gate.HOSTS[plugin["format"]]
        module = Path(plugin["path"]) / "Contents/MacOS" / installer.NAME
        members = list(range(1, instances + 1))
        binding = self.a1_binding(rate, 1)
        return {
            "schema": "tone3000.live-host-receipt.v1", "status": "verified",
            "prepared_only": False, "diagnostic_only": False,
            "claims": {"live_host_verification": True, "realtime_a2": False},
            "blocking_readback": False, "diagnostic_probe": False, "private_probe": False,
            "host": host, "format": plugin["format"], "package_sha256": self.approved.package_sha256,
            "plugin_format_and_path": {"format": plugin["format"], "path": plugin["path"]},
            "plugin_bundle_sha256": plugin["sha256"],
            "loaded_module_identity": {"module_path": str(module), "bundle_path": plugin["path"],
                                       "bundle_sha256": plugin["sha256"], "process_id": 1234},
            "loaded_module_sha256": digest(module), "plugin_process_identity": "pid=1234",
            "fixture_sha256": digest(self.fixture), "receipt_timestamp_utc": datetime.now(timezone.utc).isoformat().replace("+00:00", "Z"),
            "sample_rate": rate, "block_size": block, "instance_count": instances,
            "rendered_output_sha256": "2" * 64,
            "host_version_and_build": dict(manifest["hosts"][host]),
            "grouped_instance_membership_and_sequence": {"membership": members, "sequence": members},
            "signin_record_sha256": self.signin(manifest)[1],
            "GPU_or_CPU_path": "GPU", "a1_gpu_binding": binding,
            "gpu_status_message": f"GPU audio · GPU blocks 32 · Fallback 0 · +{binding['gpu_added_latency_samples']} samples",
            "cpu_fallback_result": {"passed": True},
            "fallback_eligibility_and_reason": {"eligible": True, "gpu_eligible": True, "reason": "GPU available"},
            "grouped_deadline_and_fallback": {"deadline_met": True, "fallback": {"passed": True}},
            "impulse_latency_frames": 384, "full_tail_completed": True, "state_restore_after_restart": True,
            "no_dialog_or_error": True, "editor_rendering_separate_from_audio": True,
            "fresh_host_restart": True, "model_changes": True,
            "sdk_pulp_vellum_archive_digests": {
                "pulp_sdk_archive_sha256": self.approved.sdk_archive_sha256,
                "vellum_archive_sha256": self.approved.vellum_archive_sha256},
            "provenance": dict(manifest["provenance"]),
            "load_result": True, "audio_render_result": True, "editor_open_and_close": True,
        }

    @staticmethod
    def a1_binding(rate, stages):
        conversion = {44100: 29, 48000: 0, 96000: 76}[rate]
        pdc = A1_PDC[rate][stages]
        return {
            "model_sha256": A1_MODEL_SHA256, "model_sample_rate": 48000,
            "profile": "A1 WaveNet", "stage_count": stages, "lead_blocks": 2,
            "stage_delay_samples": 384, "reported_pdc_samples": pdc,
            "gpu_added_latency_samples": pdc - conversion,
        }

    def signin_record(self, manifest):
        fmt = manifest["plugin"]["format"]
        return {"schema": "tone3000.live-signin-record.v1", "status": "verified",
                "format": fmt, "host": gate.HOSTS[fmt],
                "plugin_bundle_sha256": manifest["plugin"]["sha256"],
                "source_commit": self.approval["source"],
                "manifest_sha256": hashlib.sha256(json.dumps(manifest, allow_nan=False).encode()).hexdigest(),
                "recorded_timestamp_utc": manifest["created_utc"].replace("+00:00", "Z"),
                "catalog_auth_persisted": True, "explicit_logout": True}

    def signin(self, manifest):
        """The format's one record: the same bytes for every cell of one installed bundle."""
        record = self.signin_record(manifest)
        path = self.root / f"signin-{manifest['plugin']['format']}-{record['manifest_sha256'][:16]}.json"
        return str(path), save(path, record)

    def shot(self, name):
        path = self.root / f"shot-{name}.png"
        path.write_bytes(png(name))
        return {"path": str(path), "sha256": digest(path)}

    def recording(self, name):
        path = self.root / f"take-{name}.wav"
        path.write_bytes(wav(name))
        return {"path": str(path), "sha256": digest(path)}

    def add_tiers(self, receipt, cell="cell"):
        """Turn an A1 observation into a release cell that showed Lite and then Full."""
        added = gate.A2_ADDED_LATENCY[receipt["sample_rate"]]
        start = datetime.fromisoformat(receipt["receipt_timestamp_utc"].replace("Z", "+00:00"))

        def stamp(seconds):
            return (start + timedelta(seconds=seconds)).isoformat().replace("+00:00", "Z")

        tiers = {}
        for number, tier in enumerate(("A2Lite", "A2Full")):
            instances = []
            for index in range(1, receipt["instance_count"] + 1):
                row = {"index": index, "tier_screenshot": self.shot(f"{cell}-{tier}-button"),
                       "instance_id": receipt["grouped_instance_membership_and_sequence"]["membership"][index - 1]}
                for step, (name, seconds) in enumerate((("play_start", 1), ("play_end", 31),
                                                        ("restart_start", 32), ("restart_end", 62))):
                    row[name] = {"utc": stamp(number * 62 + seconds),
                                 "text": gate.a2_status(100 + step * 50, added),
                                 "screenshot": self.shot(f"{cell}-{tier}-{index}-{name}")}
                if receipt["host"] == "standalone" and receipt["instance_count"] == 4:
                    row["process_id"] = receipt["loaded_module_identity"]["process_id"] + index - 1
                    if index != 2:  # one copy holds the GPU, not necessarily the first
                        for name in ("play_start", "play_end", "restart_start", "restart_end"):
                            row[name]["text"] = "CPU audio · GPU preferred · Another app is using A2 GPU audio. Using CPU."
                instances.append(row)
            tiers[tier] = {"tier": tier, "result": "gpu", "model_sha256": gate.A2_MODEL_SHA256,
                           "model_id": gate.A2_MODEL_IDS[tier],
                           "restart": "audio_device" if receipt["host"] == "standalone" else "transport",
                           "instances": instances, "audio": {"method": "ear", "no_audible_fault": True},
                           "impulse_latency_frames": 384}
        receipt.pop("a1_gpu_binding", None)
        receipt.pop("impulse_latency_frames", None)
        receipt["tier_observations"] = tiers
        receipt["receipt_timestamp_utc"] = stamp(125)
        receipt["gpu_status_message"] = next(row["play_end"]["text"] for row in tiers["A2Full"]["instances"]
                                             if row["play_end"]["text"].startswith("GPU"))
        return receipt

    def entry(self, manifest, receipt, suffix=""):
        pair = {}
        for name, obj in (("manifest", manifest), ("receipt", receipt)):
            path = self.root / f"{name}{suffix}.json"
            pair[name] = str(path)
            pair[name + "_sha256"] = save(path, obj)
        pair["signin_record"], pair["signin_record_sha256"] = self.signin(manifest)
        return pair

    def check(self):
        return gate.verify(self.approved, self.entry(self.manifest, self.receipt))

    def cli(self, *options):
        out = io.StringIO()
        with redirect_stdout(out):
            gate.main(["--installer-receipt", str(self.approval_path),
                       "--installer-receipt-sha256", self.pin, *options])
        return json.loads(out.getvalue())

    def test_single_cell_cli(self):
        args = []
        for key, value in self.entry(self.manifest, self.receipt).items():
            args.extend(("--" + key.replace("_", "-"), value))
        result = self.cli(*args)
        self.assertEqual(result["mechanical_schema_check"], "passed")
        self.assertEqual(result["process_identity"], "declared_receipt_observation")
        self.assertFalse(result["realtime_a2_claim"])
        self.assertEqual(result["package_sha256"], self.approved.package_sha256)
        with self.assertRaises(SystemExit):
            self.cli(*args, "--collection", "different")

    def select_successor(self):
        self.approval.update(version="0.0.5", a2_release_pair=self.A2_PAIR,
                             a2_calibration_receipt_sha256="2" * 64, a2_timing_manifest_sha256="3" * 64)
        approval = mock.patch.object(installer, "APPROVED_SDK_V005", installer.APPROVED_SDK)
        approval.start()
        self.addCleanup(approval.stop)

    def test_v005_rejects_a_v4_sdk_even_with_a_rehashed_receipt(self):
        self.select_successor()
        other = installer.APPROVED_SDK._replace(sdk="9.9.8")
        with mock.patch.object(installer, "APPROVED_SDK_V005", other):
            for injected in ({}, {"release_version": "0.0.4"}):
                with self.subTest(injected=injected), self.assertRaises(ValueError):
                    pin = save(self.approval_path, {**self.approval, **injected})
                    gate.read_installer(self.approval_path, pin, release_version="0.0.5")

    def test_v005_requires_the_ordered_gpu_pair_and_both_receipt_pins(self):
        self.select_successor()
        for change in ({"a2_execution": "cpu"}, {"a2_release_pair": self.A2_PAIR[::-1]},
                       {"a2_release_pair": [self.A2_PAIR[0]] * 2}, {"a2_release_pair": None},
                       {"a2_release_pair": [self.A2_PAIR[0], "Mac98,1-25A100a-full.json"]},
                       {"a2_calibration_receipt_sha256": None}, {"a2_timing_manifest_sha256": None},
                       {"a2_timing_manifest_sha256": "0" * 64}, {"a2_calibration_receipt_sha256": "x"}):
            changed = {**self.approval, **change}
            pin = save(self.approval_path, {key: value for key, value in changed.items() if value is not None})
            with self.subTest(change=change), self.assertRaises(ValueError):
                gate.read_installer(self.approval_path, pin, release_version="0.0.5")

    def test_v005_live_installer_rejects_supported_alternative_pair(self):
        self.select_successor()
        pin = save(self.approval_path, self.approval)
        gate.read_installer(self.approval_path, pin, release_version="0.0.5")
        other = ["Mac9,6-25A100a-lite.json", "Mac9,6-25A100a-full.json"]
        self.approval["a2_release_pair"] = other
        pin = save(self.approval_path, self.approval)
        with self.assertRaisesRegex(ValueError, "not the reviewed calibration pair"):
            gate.read_installer(self.approval_path, pin, release_version="0.0.5")
        with mock.patch.dict(stage_a2_calibration.RELEASE_A2_PAIRS, {"0.0.5": tuple(other)}):
            self.assertEqual(gate.read_installer(self.approval_path, pin, release_version="0.0.5").a2_release_pair, other)

    def test_v005_requires_explicit_selection_and_checks_standalone_version(self):
        self.select_successor()
        manifest = self.inventory("Standalone", version="0.0.5")
        self.approval["bundle_sha256_by_format"]["Standalone"] = manifest["plugin"]["sha256"]
        self.pin = save(self.approval_path, self.approval)
        item = self.entry(manifest, self.observation(manifest, 48000, 128, 1))
        args = [arg for key, value in item.items() for arg in ("--" + key.replace("_", "-"), value)]
        self.assertEqual(self.cli("--release-version", "0.0.5", *args)["mechanical_schema_check"], "passed")
        with self.assertRaisesRegex(SystemExit, "expected installer receipt for TONE3000 0.0.4"):
            self.cli(*args)
        with self.assertRaisesRegex(ValueError, "installed plug-in identity"):
            gate.verify(gate.read_installer(self.approval_path, self.pin, release_version="0.0.5"),
                        self.entry(self.manifest, self.receipt))

    def test_unrecognized_release_version_cannot_admit_an_installer(self):
        pin = save(self.approval_path, {**self.approval, "version": "0.0.3"})
        with self.assertRaises(ValueError):
            gate.read_installer(self.approval_path, pin, release_version="0.0.3")

    def test_pins_and_installer_checks(self):
        with self.assertRaisesRegex(ValueError, "SHA-256 mismatch"):
            gate.read_installer(self.approval_path, "0" * 64)
        for key, value in (("sdk", "1.315.0"), ("sdk", "1.319.0"), ("sdk", "1.320.0"),
                           ("vellum_version", "0.2.12"),
                           ("pulp", "1" * 40), ("sdk_archive_sha256", "2" * 64),
                           ("vellum_archive_sha256", "3" * 64),
                           ("sdk_archive_sha256", "b5ec0380491de70abaebb54f9d39ad5b7c513cead557977d84467c77858830be"),
                           ("sdk_archive_sha256", "345f6f49787806f93ee887b339220e9322266afdf10b85db0eda626fcca10fac"),
                           ("sdk_archive_sha256", "fed648cea434423c072c1001e3a9b9f7bb7e38090e9ddc46fe4007a3ad9ec9a5"),
                           ("source", "not-a-commit"), ("package_size", False), ("version", "0.0.3")):
            with self.subTest(key=key), self.assertRaises(ValueError):
                pin = save(self.approval_path, {**self.approval, key: value})
                gate.read_installer(self.approval_path, pin)
        for key in ("manifest_sha256", "receipt_sha256"):
            for invalid in (None, 1, "0" * 64):
                with self.subTest(key=key, pin=invalid), self.assertRaises(ValueError):
                    gate.verify(self.approved, {**self.entry(self.manifest, self.receipt), key: invalid})

    def test_apple_only_or_old_approval_cannot_admit_host_evidence(self):
        legacy = {**self.approval, "schema": "tone3000.installer-validation.v1"}
        missing = self.approval.copy()
        missing.pop("pace_verified_aax_sha256", None)
        incomplete = self.approval.copy()
        incomplete["bundle_sha256_by_format"] = {"AAX": "1" * 64}
        no_protection_verdict = self.approval.copy()
        del no_protection_verdict["copy_protected"]
        for record in (legacy, missing, incomplete, no_protection_verdict,
                       {**self.approval, "pace_verified": False},
                       {**self.approval, "pace_verified": 1},
                       {**self.approval, "copy_protected": True},
                       {**self.approval, "copy_protected": 0},
                       {**self.approval, "pace_verified_aax_sha256": "0" * 64}):
            pin = save(self.approval_path, record)
            with self.assertRaises(ValueError):
                gate.read_installer(self.approval_path, pin)

    def test_bundle_inventory_rejects_missing_extra_and_aax_contradiction(self):
        for inventory in (
                {fmt: "1" * 64 for fmt in gate.HOSTS if fmt != "AU"},
                {**self.approval["bundle_sha256_by_format"], "Unexpected": "1" * 64},
                {**self.approval["bundle_sha256_by_format"], "AAX": "2" * 64}):
            with self.subTest(inventory=inventory), self.assertRaises(ValueError):
                pin = save(self.approval_path, {**self.approval,
                                                "bundle_sha256_by_format": inventory})
                gate.read_installer(self.approval_path, pin)
        for digest_value in (None, True, "A" * 64, "0" * 64, "short"):
            inventory = {**self.approval["bundle_sha256_by_format"], "AU": digest_value}
            with self.subTest(digest_value=digest_value), self.assertRaises(ValueError):
                pin = save(self.approval_path, {**self.approval,
                                                "bundle_sha256_by_format": inventory})
                gate.read_installer(self.approval_path, pin)

    def test_aax_matches_installer_even_if_local_receipt_and_manifest_agree(self):
        manifest = self.inventory("AAX")
        observation = self.observation(manifest, 48000, 128, 1)
        self.approved.pace_verified_aax_sha256 = "a" * 64
        self.approved.bundle_sha256_by_format["AAX"] = manifest["plugin"]["sha256"]
        with self.assertRaisesRegex(ValueError, "AAX bundle"):
            gate.verify(self.approved, self.entry(manifest, observation))

    def test_self_consistent_swapped_non_aax_bytes_cannot_use_observed_hashes(self):
        manifest = self.inventory("AU")
        receipt = self.observation(manifest, 48000, 128, 1)
        module = Path(manifest["plugin"]["path"]) / "Contents/MacOS" / installer.NAME
        module.write_bytes(b"swapped AU bytes")
        swapped = gate.bundle_sha256(Path(manifest["plugin"]["path"]))
        manifest["plugin"]["sha256"] = swapped
        receipt["plugin_bundle_sha256"] = swapped
        receipt["loaded_module_sha256"] = digest(module)
        receipt["loaded_module_identity"]["bundle_sha256"] = swapped
        with self.assertRaisesRegex(ValueError, "pinned installer payload"):
            gate.verify(self.approved, self.entry(manifest, receipt))

    def signed(self, **changes):
        """An otherwise complete cell whose record was changed before it was pinned."""
        record = {**self.signin_record(self.manifest), **changes}
        record = {key: value for key, value in record.items() if value is not None}
        path = self.root / "changed-signin.json"
        pin = save(path, record)
        item = self.entry(self.manifest, {**self.receipt, "signin_record_sha256": pin})
        item.update(signin_record=str(path), signin_record_sha256=pin)
        return item

    def test_a_complete_sign_in_record_is_accepted_once_per_format(self):
        result = gate.verify(self.approved, self.signed())
        self.assertEqual(result["signin_record_sha256"], digest(self.root / "changed-signin.json"))

    def test_a_record_cannot_serve_a_cell_of_another_prepared_manifest(self):
        build = self.receipt["host_version_and_build"]["build"]
        earlier = {**self.manifest, "note": f"same format, bundle and source, host before build {build}"}
        record = self.signin_record(earlier)
        with self.assertRaisesRegex(ValueError, "another prepared manifest"):
            gate.verify(self.approved, self.signed(manifest_sha256=record["manifest_sha256"]))

    def test_the_reported_pdc_must_agree_with_the_a1_binding(self):
        total = self.receipt["a1_gpu_binding"]["reported_pdc_samples"]
        gate.verify(self.approved, self.entry(self.manifest, {**self.receipt, "reported_pdc_samples": total}))
        for wrong, message in ((total + 128, "contradicts the A1 binding"), (str(total), "whole number"),
                               (True, "whole number")):
            with self.subTest(value=wrong), self.assertRaisesRegex(ValueError, message):
                gate.verify(self.approved, self.entry(self.manifest, {**self.receipt, "reported_pdc_samples": wrong}))

    def test_an_ordinary_entry_holds_only_its_files_and_digests(self):
        entry = self.entry(self.manifest, self.receipt)
        for extra in ({"explicit_logout": False}, {"note": "x"}):
            with self.subTest(extra=extra), self.assertRaisesRegex(ValueError, "unexpected cell input fields"):
                gate.verify(self.approved, {**entry, **extra})

    def test_every_accepted_observation_spelling_passes_the_closed_shapes(self):
        group = self.receipt["grouped_instance_membership_and_sequence"]
        members = group["membership"]
        deadline = self.receipt["grouped_deadline_and_fallback"]
        eligibility = self.receipt["fallback_eligibility_and_reason"]
        for field, value in (
                ("load_result", {"verified": True}),
                ("GPU_or_CPU_path", {"selected_path": "GPU"}),
                ("grouped_instance_membership_and_sequence", {"members": members, "output_sequence": members}),
                ("grouped_instance_membership_and_sequence",
                 {"groups": [{"instance_id": item, "passed": True} for item in members], "order": members}),
                ("grouped_deadline_and_fallback",
                 {"within_deadline": True, "fallback_result": {"success": True}, "status": "passed",
                  "deadline_met": deadline.get("deadline_met", True)}),
                ("fallback_eligibility_and_reason",
                 {**{k: v for k, v in eligibility.items() if k != "reason"},
                  "eligibility_reason": eligibility["reason"], "verified": True})):
            with self.subTest(field=field, value=value):
                gate.verify(self.approved, self.entry(self.manifest, {**self.receipt, field: value}))
                wrong = {**value, "catalog_session_persisted": False}
                with self.assertRaisesRegex(ValueError, f"unexpected fields in {field}"):
                    gate.verify(self.approved, self.entry(self.manifest, {**self.receipt, field: wrong}))

    def test_refuses_a_missing_sign_in_record(self):
        item = self.entry(self.manifest, self.receipt)
        for changes in ({"signin_record": str(self.root / "absent.json")}, {"signin_record": None},
                        {"signin_record_sha256": None}):
            with self.subTest(changes=changes), self.assertRaises((ValueError, OSError)):
                gate.verify(self.approved, {key: value for key, value in {**item, **changes}.items()
                                            if value is not None})

    def test_refuses_a_record_of_another_format_bundle_or_commit(self):
        for reason, changes in (("another format or host", {"format": "CLAP"}),
                                ("another format or host", {"host": "logic"}),
                                ("another installed bundle", {"plugin_bundle_sha256": "3" * 64}),
                                ("another source commit", {"source_commit": "3" * 40})):
            with self.subTest(changes=changes), self.assertRaisesRegex(ValueError, reason):
                gate.verify(self.approved, self.signed(**changes))

    def test_refuses_an_incomplete_or_failed_record(self):
        for changes in ({"status": "pending"}, {"schema": "tone3000.live-signin-record.v0"},
                        {"catalog_auth_persisted": None}, {"explicit_logout": None},
                        {"catalog_auth_persisted": False}, {"explicit_logout": "failed"},
                        {"recorded_timestamp_utc": "2000-01-01T00:00:00Z"}, {"account": "someone"}):
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                gate.verify(self.approved, self.signed(**changes))

    def test_refuses_a_cell_that_claims_sign_in_observations_itself(self):
        for key in ("catalog_auth_persisted", "explicit_logout", "sign_in", "signed_out", "logout"):
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, "cannot carry sign-in"):
                gate.verify(self.approved, self.entry(self.manifest, {**self.receipt, key: True}))

    def test_refuses_a_hidden_or_nested_sign_in_claim_and_unknown_cell_fields(self):
        host = self.receipt["host_version_and_build"]
        for changes, message in (
                ({"sign-in": True}, "cannot carry sign-in"), ({"Logged In": True}, "cannot carry sign-in"),
                ({"host_version_and_build": {**host, "explicit_logout": True}}, "cannot carry sign-in"),
                ({"model_changes": {"passed": True, "rows": [{"signed-out": True}]}}, "cannot carry sign-in"),
                ({"account_note": "x"}, "unexpected receipt fields")):
            with self.subTest(changes=changes), self.assertRaisesRegex(ValueError, message):
                gate.verify(self.approved, self.entry(self.manifest, {**self.receipt, **changes}))

    def test_no_nested_object_can_hold_a_second_result(self):
        extra = {"catalog_session_persisted": False}
        for field, value in self.receipt.items():
            if isinstance(value, dict) and field not in ("provenance", "tier_observations"):
                with self.subTest(field=field), self.assertRaises(ValueError):
                    gate.verify(self.approved, self.entry(self.manifest, {**self.receipt, field: {**value, **extra}}))
        for changes, message in (
                ({"host_version_and_build": {**self.receipt["host_version_and_build"], **extra}},
                 "unexpected fields in host_version_and_build"),
                ({"reported_pdc_samples": extra}, "unexpected fields in reported_pdc_samples"),
                ({"load_result": {"passed": True, **extra}}, "unexpected fields in load_result"),
                ({"provenance": {**self.receipt["provenance"], **extra}}, "unexpected fields in provenance")):
            with self.subTest(message=message), self.assertRaisesRegex(ValueError, message):
                gate.verify(self.approved, self.entry(self.manifest, {**self.receipt, **changes}))

    def test_provenance_is_closed_in_the_manifest_too(self):
        extra = {"catalog_session_persisted": "no"}
        manifest = {**self.manifest, "provenance": {**self.manifest["provenance"], **extra}}
        receipt = {**self.receipt, "provenance": {**self.receipt["provenance"], **extra}}
        with self.assertRaisesRegex(ValueError, "unexpected fields in provenance"):
            gate.verify(self.approved, self.entry(manifest, receipt))

    def test_an_a2_cell_holds_no_second_result_either(self):
        entries = self.collection("A2Lite", cells={("VST3", 48000, 128, 1)})
        item = entries[0]
        receipt = json.loads(Path(item["receipt"]).read_bytes())
        extra = {"catalog_session_persisted": False}
        for field in ("host_version_and_build", "sdk_pulp_vellum_archive_digests"):
            changed = {**receipt, field: {**receipt[field], **extra}}
            entry = dict(item, receipt_sha256=save(Path(item["receipt"]), changed))
            with self.subTest(field=field), self.assertRaisesRegex(ValueError, f"unexpected fields in {field}"):
                gate.verify(self.approved, entry, a2_tier="A2Lite", evidence=self.args)

    def test_refuses_a_record_made_before_the_manifest(self):
        created = datetime.fromisoformat(self.manifest["created_utc"])
        early = (created - timedelta(seconds=1)).isoformat().replace("+00:00", "Z")
        with self.assertRaisesRegex(ValueError, "outside prepared observation window"):
            gate.verify(self.approved, self.signed(recorded_timestamp_utc=early))

    def test_a_finalized_cell_cannot_name_a_later_sign_in_record(self):
        created = datetime.fromisoformat(self.manifest["created_utc"])
        when = (created + timedelta(seconds=1)).isoformat().replace("+00:00", "Z")
        self.receipt["receipt_timestamp_utc"] = when
        gate.verify(self.approved, self.signed(recorded_timestamp_utc=when))
        later = (created + timedelta(seconds=2)).isoformat().replace("+00:00", "Z")
        with self.assertRaisesRegex(ValueError, "sign-in record postdates"):
            gate.verify(self.approved, self.signed(recorded_timestamp_utc=later))

    def test_ordinary_details_belong_in_separate_notes(self):
        self.receipt["load_result"] = {"passed": True}
        self.check()
        self.receipt["load_result"]["details"] = "supplementary notes"
        with self.assertRaisesRegex(ValueError, "unexpected fields in load_result"):
            self.check()

    def test_a_record_observation_is_exactly_true_or_passed(self):
        gate.verify(self.approved, self.signed(explicit_logout={"passed": True}))
        for value in ({"passed": True, "persisted": False}, {"passed": 1}, "passed", 1, {"ok": True}):
            with self.subTest(value=value), self.assertRaisesRegex(ValueError, "must be true or"):
                gate.verify(self.approved, self.signed(catalog_auth_persisted=value))

    def test_refuses_a_changed_record(self):
        item = self.entry(self.manifest, self.receipt)
        path = Path(item["signin_record"])
        save(path, {**json.loads(path.read_text()), "recorded_timestamp_utc": self.now[:-1] + "0Z"})
        with self.assertRaisesRegex(ValueError, "SHA-256 mismatch"):
            gate.verify(self.approved, item)
        item["signin_record_sha256"] = digest(path)
        with self.assertRaisesRegex(ValueError, "names another sign-in record"):
            gate.verify(self.approved, item)

    def test_a_collection_takes_one_record_per_format(self):
        entries = self.collection()
        manifest = json.loads(Path(entries[1]["manifest"]).read_bytes())
        receipt = json.loads(Path(entries[1]["receipt"]).read_bytes())
        path = self.root / "second-signin.json"
        pin = save(path, {**self.signin_record(manifest), "explicit_logout": {"passed": True}})
        entries[1] = self.entry(manifest, {**receipt, "signin_record_sha256": pin}, "-second")
        entries[1].update(signin_record=str(path), signin_record_sha256=pin)
        with self.assertRaisesRegex(ValueError, "multiple sign-in records"):
            gate.verify_collection(self.approved, entries)

    def tiers(self, change=None, *, instances=1):
        receipt = self.add_tiers(self.observation(self.manifest, 48000, 128, instances))
        if change is not None:
            change(receipt["tier_observations"], receipt)
        return gate.verify(self.approved, self.entry(self.manifest, receipt, "-tiers"))

    def refuse(self, message, change, **kwargs):
        with self.assertRaisesRegex(ValueError, message):
            self.tiers(change, **kwargs)

    def test_a_cell_with_lite_then_full_is_accepted(self):
        for instances in (1, 4):
            result = self.tiers(instances=instances)
            self.assertFalse(result["realtime_a2_claim"])
            self.assertEqual(len(result["status_screenshot_sha256"]), 2 * 4 * instances)

    def test_a_restart_may_read_gpu_selected_and_a_recording_may_stand_for_the_listener(self):
        def change(tiers, _):
            for tier in ("A2Lite", "A2Full"):
                for name in ("restart_start", "restart_end"):
                    sample = tiers[tier]["instances"][0][name]
                    sample["text"] = sample["text"].replace("GPU audio", "GPU selected").replace(
                        "Fallback 0", "Fallback 1")
                tiers[tier]["audio"] = {"method": "cpu_reference", "capture": self.recording(tier + "-capture"),
                                        "reference": self.recording(tier + "-reference"),
                                        "residual_dbfs": -101.0, "tolerance_dbfs": -95}
        self.tiers(change)

    def test_refuses_a_missing_or_extra_tier(self):
        self.refuse("exactly the A2Lite and A2Full", lambda tiers, _: tiers.pop("A2Full"))
        self.refuse("exactly the A2Lite and A2Full", lambda tiers, _: tiers.pop("A2Lite"))
        self.refuse("exactly the A2Lite and A2Full", lambda tiers, _: tiers.update(A1={}))
        self.refuse("each of the 4 instances",
                    lambda tiers, _: tiers["A2Full"]["instances"].pop(), instances=4)

    def test_refuses_and_names_a_cpu_or_unsupported_tier(self):
        for result in ("cpu", "unsupported"):
            self.refuse(f"A2Full was {result}: not measured",
                        lambda tiers, _: tiers.update(A2Full={"result": result, "reason": "not measured"}))

    def test_refuses_swapped_tiers(self):
        def whole(tiers, _):
            tiers["A2Lite"], tiers["A2Full"] = tiers["A2Full"], tiers["A2Lite"]

        def relabeled(tiers, _):
            whole(tiers, _)
            for tier in tiers:
                tiers[tier].update(tier=tier, model_id=gate.A2_MODEL_IDS[tier])
        self.refuse("another tier or model", whole)
        self.refuse("out of order", relabeled)
        self.refuse("another tier or model",
                    lambda tiers, _: tiers["A2Full"].update(model_id=gate.A2_MODEL_IDS["A2Lite"]))
        self.refuse("another tier or model",
                    lambda tiers, _: tiers["A2Full"].update(model_sha256="1" * 64))

    def test_refuses_evidence_copied_between_tiers_moments_or_recordings(self):
        def button(tiers, _):
            tiers["A2Full"]["instances"][0]["tier_screenshot"] = tiers["A2Lite"]["instances"][0]["tier_screenshot"]

        def moment(tiers, _):
            row = tiers["A2Full"]["instances"][0]
            row["restart_end"]["screenshot"] = row["play_end"]["screenshot"]

        def recording(tiers, _):
            audio = {"method": "cpu_reference", "capture": self.recording("same"), "reference": self.recording("cpu"),
                     "residual_dbfs": -101, "tolerance_dbfs": -95}
            for row in tiers.values():
                row["audio"] = audio
        def itself(tiers, _):
            tiers["A2Full"]["audio"] = {"method": "cpu_reference", "capture": self.recording("one"),
                                        "reference": self.recording("one"), "residual_dbfs": -101, "tolerance_dbfs": -95}
        self.refuse("one file with itself", itself)
        self.refuse("A2Full reuses a screenshot", button)
        self.refuse("A2Full reuses a screenshot", moment)
        self.refuse("same recording", recording)

        def copied(first, second):
            """Two files at their own paths that hold the same bytes."""
            one, other = self.recording(first), self.recording(second)
            Path(other["path"]).write_bytes(Path(one["path"]).read_bytes())
            return one, {**other, "sha256": one["sha256"]}

        def copied_reference(tiers, _):
            capture, reference = copied("live", "offline")
            tiers["A2Lite"]["audio"] = {"method": "cpu_reference", "capture": capture, "reference": reference,
                                        "residual_dbfs": -101, "tolerance_dbfs": -95}

        def copied_capture(tiers, _):
            for row, capture in zip(tiers.values(), copied("lite-take", "full-take")):
                row["audio"] = {"method": "cpu_reference", "capture": capture, "reference": self.recording("cpu"),
                                "residual_dbfs": -101, "tolerance_dbfs": -95}
        self.refuse("one file with itself", copied_reference)
        self.refuse("same recording", copied_capture)
        self.refuse("out of order", lambda tiers, _: tiers.update(
            A2Full={**tiers["A2Full"], "instances": deepcopy(tiers["A2Lite"]["instances"])}))

    def test_refuses_status_counters_and_timing_that_do_not_show_the_gpu(self):
        def edit(name, **changes):
            return lambda tiers, _: tiers["A2Lite"]["instances"][0][name].update(changes)
        added = gate.A2_ADDED_LATENCY[48000]
        line = gate.a2_status(150, added)
        for text in ("CPU audio · GPU preferred", line.replace("Fallback 0", "Fallback 0 · CPU NAM 1"),
                     "Dropout · CPU until audio restarts", line.replace("GPU audio", "GPU selected"),
                     f"GPU audio · GPU blocks 150 · Fallback 0 · +{added} samples",
                     line.replace("realtime 1 · SDK fallback 0", "realtime 0 · SDK fallback 1"),
                     line.replace("realtime 1", "realtime 2")):
            self.refuse("does not show A2 audio", edit("play_end", text=text))
        selected = line.replace("GPU audio", "GPU selected")
        for text in (line.replace("Fallback 0", "Fallback 1"), selected):
            self.refuse("never prints together", edit("restart_end", text=text))
        for text in (line.replace("blocks 150", "blocks 0150"), selected.replace("Fallback 0", "Fallback 01")):
            self.refuse("does not show A2 audio", edit("restart_end", text=text))

        def rising(tiers, _):
            row = tiers["A2Lite"]["instances"][0]
            for name, count in (("restart_start", 1), ("restart_end", 2)):
                row[name]["text"] = row[name]["text"].replace("GPU audio", "GPU selected").replace(
                    "Fallback 0", f"Fallback {count}")
        self.refuse("no new fallback", rising)

        def earlier(tiers, _):
            row = tiers["A2Lite"]["instances"][0]
            for name in ("restart_start", "restart_end"):
                row[name]["text"] = row[name]["text"].replace("GPU audio", "GPU selected").replace(
                    "Fallback 0", "Fallback 1")
        self.tiers(earlier)
        self.refuse("more GPU blocks", edit("play_end", text=line.replace("150", "100")))
        def short(tiers, _):
            row = tiers["A2Lite"]["instances"][0]
            end = datetime.fromisoformat(row["play_end"]["utc"].replace("Z", "+00:00"))
            row["play_start"]["utc"] = (end - timedelta(seconds=29)).isoformat().replace("+00:00", "Z")
        self.refuse("30 seconds", short)
        self.refuse("stop and restart", lambda tiers, _: tiers["A2Lite"].update(restart="audio_device"))
        self.refuse("cell status differs",
                    lambda _, receipt: receipt.update(gpu_status_message=line.replace("150", "151")))

    def test_refuses_a_fault_a_weak_tolerance_and_changed_files(self):
        def audio(**value):
            return lambda tiers, _: tiers["A2Full"].update(audio=value)

        def compared(residual, tolerance):
            return audio(method="cpu_reference", capture=self.recording("c"), reference=self.recording("r"),
                         residual_dbfs=residual, tolerance_dbfs=tolerance)
        self.refuse("heard no fault", audio(method="ear", no_audible_fault=False))
        self.refuse("beyond the stated tolerance", compared(-90, -95))
        self.refuse("beyond the stated tolerance", compared(-60, -40))

        def changed(tiers, _):
            Path(tiers["A2Full"]["instances"][0]["play_end"]["screenshot"]["path"]).write_bytes(b"other")
        self.refuse("differs from its SHA-256", changed)

    def test_refuses_extra_fields_and_a_cell_that_also_claims_another_proof(self):
        def row(tiers, _):
            return tiers["A2Full"]["instances"][0]

        def compared(**changes):
            def change(tiers, _):
                tiers["A2Full"]["audio"] = {"method": "cpu_reference", "capture": self.recording("c"),
                                            "reference": self.recording("r"), "residual_dbfs": -101,
                                            "tolerance_dbfs": -95, **changes}
            return change
        self.refuse("exact A2Full observation fields", lambda tiers, _: tiers["A2Full"].update(note="x"))
        self.refuse("exact A2Full instance 1 fields", lambda *a: row(*a).update(note="x"))
        self.refuse("exact A2Full instance 1 fields", lambda *a: row(*a).update(index=2))
        self.refuse("exact fields in A2Full", lambda *a: row(*a)["play_end"].update(note="x"))
        self.refuse("exactly a path", lambda *a: row(*a)["tier_screenshot"].update(note="x"))
        self.refuse("exact A2Full comparison fields", compared(note="x"))
        self.refuse("from a recording host, or a listener", compared(method="by eye"))
        self.refuse("without an A1 binding or A2 claim",
                    lambda _, receipt: receipt.update(a1_gpu_binding=self.a1_binding(48000, 1)))
        for name, value in (("model_sha256", "1" * 64), ("model_sha256", gate.A2_MODEL_SHA256),
                            ("reported_pdc_samples", 0),
                            ("reported_pdc_samples", gate.A2_ADDED_LATENCY[48000]),
                            ("impulse_latency_frames", 0), ("impulse_latency_frames", 768)):
            self.refuse("states no model or delay", lambda _, receipt: receipt.update({name: value}))

    def test_four_standalone_copies_share_one_gpu(self):
        added = gate.A2_ADDED_LATENCY[48000]
        busy = "CPU audio · GPU preferred · Another app is using A2 GPU audio. Using CPU."
        gpu = gate.a2_status(150, added)
        manifest = self.inventory("Standalone")
        self.approval["bundle_sha256_by_format"]["Standalone"] = manifest["plugin"]["sha256"]
        self.pin = save(self.approval_path, self.approval)
        self.approved = gate.read_installer(self.approval_path, self.pin)

        def check(change=None):
            receipt = self.add_tiers(self.observation(manifest, 48000, 128, 4), "standalone")
            if change is not None:
                change(receipt["tier_observations"]["A2Full"]["instances"])
            return gate.verify(self.approved, self.entry(manifest, receipt, "-standalone"))

        check()

        def sample(index, name, text):
            return lambda rows: rows[index][name].update(text=text)

        def second_gpu(rows):
            for step, name in enumerate(("play_start", "play_end")):
                rows[0][name]["text"] = gpu.replace("150", str(150 + step))
        for change, message in (
                (second_gpu, "exactly 1 of 4"),
                (sample(1, "play_start", busy), "exactly 1 of 4"),
                (sample(0, "play_end", "CPU audio · GPU preferred · A2 GPU damaged"), "another program uses"),
                (sample(0, "play_end", "CPU audio · GPU preferred · A2 GPU in use"), "another program uses"),
                (sample(0, "play_end", busy + " · GPU blocks 5"), "another program uses"),
                (sample(0, "play_end", "CPU audio · A2 failed · " + busy), "another program uses"),
                (sample(0, "play_end", "CPU audio · GPU preferred · Not " + busy.split(" · ")[2]), "another program uses"),
                (sample(0, "play_end", "CPU fallback · GPU blocks 01 · Fallback 1 · " + busy.split(" · ")[2] + " · +768 samples"),
                 "another program uses"),
                (sample(0, "play_end", busy + " · A2 workers realtime 1 · SDK fallback 0"),
                 "another program uses"),
                (lambda rows: rows[0].update(process_id=rows[1]["process_id"]), "4 separate copies"),
                (lambda rows: rows[0].update(process_id=0), "process id"),
                (lambda rows: rows[0].pop("process_id"), "exact A2Full instance 1 fields"),
                (lambda rows: rows[1].update(process_id=99), "different copies of the app"),
                (lambda rows: rows[2].update(instance_id=4), "grouped instance")):
            with self.subTest(message=message), self.assertRaisesRegex(ValueError, message):
                check(change)
        def shift(tier, rows, names, seconds):
            for row in rows:
                for name in names:
                    at = datetime.fromisoformat(tier["instances"][row][name]["utc"].replace("Z", "+00:00"))
                    tier["instances"][row][name]["utc"] = (at + timedelta(seconds=seconds)).isoformat().replace("+00:00", "Z")

        def windows(rows_to_move, names, seconds, message):
            receipt = self.add_tiers(self.observation(manifest, 48000, 128, 4), "standalone")
            shift(receipt["tier_observations"]["A2Lite"], rows_to_move, names, seconds)
            with self.assertRaisesRegex(ValueError, message):
                gate.verify(self.approved, self.entry(manifest, receipt, "-standalone"))

        windows((0,), ("play_start", "play_end"), -40, "not one observation window")
        # Each copy plays 30 s and each sample is within the spread, yet together they play less.
        windows((0,), ("play_start", "play_end"), -9, "all 4 copies playing")

        def nobody(receipt):
            for tier in receipt["tier_observations"].values():
                for row in tier["instances"]:
                    row["process_id"] += 5000
        receipt = self.add_tiers(self.observation(manifest, 48000, 128, 4), "standalone")
        nobody(receipt)
        with self.assertRaisesRegex(ValueError, "recorded app process"):
            gate.verify(self.approved, self.entry(manifest, receipt, "-standalone"))

        with self.assertRaisesRegex(ValueError, "does not show A2 audio"):
            self.tiers(lambda tiers, _: tiers["A2Full"]["instances"][1]["play_end"].update(text=busy),
                       instances=4)

    def test_evidence_files_must_be_whole(self):
        def chunk(kind, body):
            return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))

        def image(header=(1, 1, 8, 0, 0, 0, 0), lines=b"\0\0", extra=b""):
            return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", *header)) + extra
                    + chunk(b"IDAT", zlib.compress(lines)) + chunk(b"IEND", b""))

        def sound(samples=bytes(8), layout=(1, 2, 48000, 192000, 4, 16), extra=b""):
            body = (b"WAVE" + b"fmt " + struct.pack("<IHHIIHH", 16, *layout) + extra
                    + b"data" + struct.pack("<I", len(samples)) + samples + bytes(len(samples) % 2))
            return b"RIFF" + struct.pack("<I", len(body)) + body
        def extended(subtype, extension=22):
            body = (b"WAVE" + b"fmt " + struct.pack("<IHHIIHHHHI", 40, 0xFFFE, 1, 48000, 192000, 4, 32, extension, 32, 4)
                    + subtype + b"data" + struct.pack("<I", 4) + bytes(4))
            return b"RIFF" + struct.pack("<I", len(body)) + body
        float_subtype = bytes.fromhex("0300000000001000800000aa00389b71")
        extensible = extended(float_subtype)

        def listed(*chunks):
            body = sound()[8:] + b"".join(kind + struct.pack("<I", len(part)) + part + bytes(len(part) % 2)
                                          for kind, part in chunks)
            return b"RIFF" + struct.pack("<I", len(body)) + body

        def resized(data):
            return b"RIFF" + struct.pack("<I", len(data) - 8) + data[8:]
        def formatted(tail):
            body = (b"WAVEfmt " + struct.pack("<IHHIIHH", 16 + len(tail), 1, 2, 48000, 192000, 4, 16) + tail
                    + bytes(len(tail) % 2) + b"data" + struct.pack("<I", 8) + bytes(8))
            return b"RIFF" + struct.pack("<I", len(body)) + body
        for whole, valid in ((is_image, (png("a"), image(), image((1, 1, 16, 6, 0, 0, 0), bytes(9)))),
                             (is_recording, (wav("take"), sound(), extensible, formatted(bytes(2)),
                                             listed((b"LIST", b"INFO"), (b"LIST", b"adtl")),
                                             listed((b"note", b"odd"))))):
            for data in valid:
                with self.subTest(valid=data[:40]):
                    self.assertTrue(whole(data))
                    self.assertFalse(whole(data[:-2]))
                    self.assertFalse(whole(data[:len(data) // 2]))
                    self.assertFalse(whole(data + b"xx"))
        broken = bytearray(png("a"))
        broken[-1] ^= 1
        for name, data in (("checksum", bytes(broken)), ("signature only", b"\x89PNG\r\n\x1a\nshot"),
                           ("JPEG", b"\xff\xd8\xff\xd9"), ("undefined filter", image(lines=b"\7\0")),
                           ("short lines", image(lines=b"\0")), ("bit depth", image((1, 1, 4, 2, 0, 0, 0))),
                           ("interlaced", image((1, 1, 8, 0, 0, 0, 1))), ("method", image((1, 1, 8, 0, 1, 0, 0))),
                           ("unknown critical chunk", image(extra=chunk(b"ABCD", b"")))):
            with self.subTest(name=name):
                self.assertFalse(is_image(data))
        for name, data in (("no audio", wav("")), ("signature only", b"RIFF\0\0\0\0WAVEtake"),
                           ("partial frame", sound(bytes(7))), ("no rate", sound(layout=(1, 2, 0, 0, 4, 16))),
                           ("frame size", sound(layout=(1, 2, 48000, 96000, 2, 16))),
                           ("compressed", sound(layout=(2, 2, 48000, 192000, 4, 16))),
                           ("trailing byte", sound() + b"\0"), ("unpadded last chunk", resized(listed((b"note", b"odd"))[:-1])),
                           ("unpadded inner chunk", resized(listed((b"note", b"odd"))[:-1] + b"LIST\0\0\0\0")),
                           ("second audio", listed((b"data", bytes(4)))),
                           ("second format", listed((b"fmt ", bytes(16)))),
                           ("17-byte format", formatted(bytes(1))),
                           ("18-byte format with an extension", formatted(b"\1\0")),
                           ("40-byte plain format", formatted(bytes(24))),
                           ("short extension", extended(float_subtype, 0)),
                           ("sixteen-bit float", sound(layout=(3, 2, 48000, 192000, 4, 16))),
                           ("unknown subtype", extended(float_subtype[:2] + bytes(14))),
                           ("AIFF", b"FORM\0\0\0\x04AIFF"), ("CAF", b"caff\0\1\0\0" + bytes(12))):
            with self.subTest(name=name):
                self.assertFalse(is_recording(data))

    def test_a_sample_that_claims_the_gpu_has_gpu_blocks(self):
        def early(tiers, _):
            sample = tiers["A2Lite"]["instances"][0]["play_start"]
            sample["text"] = re.sub(r"GPU blocks \d+", "GPU blocks 0", sample["text"])
        self.refuse("before any GPU block", early)

    def test_one_tiers_capture_is_not_the_others_reference(self):
        def crossed(tiers, _):
            tiers["A2Full"]["audio"] = {
                "method": "cpu_reference", "capture": self.recording("take-full"),
                "reference": self.recording("take-lite"), "residual_dbfs": -101, "tolerance_dbfs": -95}
            tiers["A2Lite"]["audio"] = {
                "method": "cpu_reference", "capture": self.recording("take-lite"),
                "reference": self.recording("lite-cpu"), "residual_dbfs": -101, "tolerance_dbfs": -95}
        self.refuse("the other's CPU reference", crossed)

    def test_a_missing_padding_byte_says_what_to_bounce(self):
        def unpadded(tiers, _):
            take = self.recording("take-mono")
            body = (b"WAVEfmt " + struct.pack("<IHHIIHH", 16, 1, 1, 48000, 144000, 3, 24)
                    + b"data" + struct.pack("<I", 3) + bytes(3))
            Path(take["path"]).write_bytes(b"RIFF" + struct.pack("<I", len(body)) + body)
            take["sha256"] = digest(Path(take["path"]))
            tiers["A2Lite"]["audio"] = {
                "method": "cpu_reference", "capture": take, "reference": self.recording("lite-cpu"),
                "residual_dbfs": -101, "tolerance_dbfs": -95}
        self.refuse("padding byte missing; bounce in stereo or 32-bit float", unpadded)

    def test_each_tier_records_its_impulse_latency(self):
        for value in (None, -1, True, 384.0):
            self.refuse("measured impulse latency",
                        lambda tiers, _: tiers["A2Full"].update(impulse_latency_frames=value))
        self.refuse("exact A2Full observation fields", lambda tiers, _: tiers["A2Full"].pop("impulse_latency_frames"))

    def test_samples_older_than_the_window_are_refused(self):
        with mock.patch.object(sys.modules["live_tiers"], "MAX_RECEIPT_AGE", timedelta(hours=-1)):
            self.refuse("older than the observation window", lambda *_: None)

    def test_four_instances_in_one_host_play_at_the_same_time(self):
        def apart(tiers, _):
            row = tiers["A2Lite"]["instances"][0]
            for name in ("play_start", "play_end"):
                at = datetime.fromisoformat(row[name]["utc"].replace("Z", "+00:00"))
                row[name]["utc"] = (at - timedelta(seconds=40)).isoformat().replace("+00:00", "Z")
        self.refuse("with all 4 instances playing", apart, instances=4)

    def test_no_sample_comes_after_the_receipt_is_finalized(self):
        def late(tiers, receipt):
            receipt["receipt_timestamp_utc"] = tiers["A2Full"]["instances"][0]["restart_start"]["utc"]
        self.refuse("out of order|postdates", late)

    def test_indexes_are_integers_and_instance_ids_are_normalized(self):
        for index in (True, 1.0):
            self.refuse("exact A2Lite instance 1 fields",
                        lambda tiers, _: tiers["A2Lite"]["instances"][0].update(index=index))

        def padded(tiers, _):
            for tier in tiers.values():
                tier["instances"][0]["instance_id"] = "01"
        self.tiers(padded)

    def test_a_live_recording_serves_one_cell(self):
        entries = self.collection()

        def compare(index, capture, reference):
            receipt = json.loads(Path(entries[index]["receipt"]).read_bytes())
            receipt["tier_observations"]["A2Lite"]["audio"] = {
                "method": "cpu_reference", "capture": self.recording(capture),
                "reference": self.recording(reference), "residual_dbfs": -101, "tolerance_dbfs": -95}
            return {**entries[index], "receipt_sha256": save(Path(entries[index]["receipt"]), receipt)}

        first, second = [i for i, cell in enumerate(sorted(gate.CELLS)) if cell[0] != "Standalone"][:2]
        entries[first] = compare(first, "take-one", "shared-cpu")
        entries[second] = compare(second, "take-two", "shared-cpu")
        gate.verify_collection(self.approved, entries)
        entries[second] = compare(second, "take-one", "shared-cpu")
        with self.assertRaisesRegex(ValueError, "live recording is reused"):
            gate.verify_collection(self.approved, entries)
        # One cell's recording is not another cell's CPU reference, in either order.
        for captures in (("take-one", "take-two"), ("take-two", "take-one")):
            entries[first] = compare(first, captures[0], "shared-cpu")
            entries[second] = compare(second, captures[1], captures[0])
            with self.subTest(captures=captures), self.assertRaisesRegex(ValueError, "live recording is reused"):
                gate.verify_collection(self.approved, entries)
            entries[first] = compare(first, captures[0], captures[1])
            entries[second] = compare(second, captures[1], "shared-cpu")
            with self.subTest(captures=captures), self.assertRaisesRegex(ValueError, "live recording is reused"):
                gate.verify_collection(self.approved, entries)

    def cpu_collection(self, change=None, cell=("VST3", 48000, 128, 1), execution="cpu", cells=None):
        """The two tests per format of a release with A2 on the CPU. change edits one of them."""
        self.collection(cells=[])
        if execution:
            self.approval["a2_execution"] = execution
        self.pin = save(self.approval_path, self.approval)
        self.approved = gate.read_installer(self.approval_path, self.pin)
        entries = []
        for i, (fmt, rate, block, count) in enumerate(sorted(gate.CPU_CELLS if cells is None else cells)):
            receipt = self.observation(self.manifests[fmt], rate, block, count)
            binding = receipt["a1_gpu_binding"]
            self.add_tiers(receipt, f"cpu{i}")
            line = CPU_RELEASE_STATUS[count == 4]
            for tier in receipt["tier_observations"].values():
                delay = 0 if rate == 48000 else 29
                tier["result"] = "cpu"
                if fmt == "AAX":
                    tier["reported_latency_samples"] = delay
                del tier["impulse_latency_frames"]
                for row in tier["instances"]:
                    for name in ("play_start", "play_end", "restart_start", "restart_end"):
                        row[name]["text"] = line
            if execution:
                del receipt["rendered_output_sha256"]
                if fmt == "Standalone":
                    del receipt["fixture_sha256"]
            receipt.update(GPU_or_CPU_path="CPU", gpu_status_message=line, fallback_eligibility_and_reason={
                "eligible": True, "gpu_eligible": False, "reason": "A2 plays on the CPU"})
            if count == 1:
                start = datetime.fromisoformat(receipt["receipt_timestamp_utc"].replace("Z", "+00:00"))
                receipt["a1_gpu_observation"] = {
                    "result": "gpu", "a1_gpu_binding": binding, "audio": {"method": "ear", "no_audible_fault": True},
                    **{name: {"utc": (start + timedelta(seconds=seconds)).isoformat().replace("+00:00", "Z"),
                              "text": f"GPU audio · GPU blocks {blocks} · Fallback 0 · +384 samples",
                              "screenshot": self.shot(f"cpu{i}-a1-{name}")}
                       for name, seconds, blocks in (("play_start", 1, 10), ("play_end", 31, 310))}}
                receipt["receipt_timestamp_utc"] = (start + timedelta(seconds=40)).isoformat().replace("+00:00", "Z")
            if change and (fmt, rate, block, count) == cell:
                change(receipt)
            entries.append(self.entry(self.manifests[fmt], receipt, f"-cpu{i}"))
        return entries

    def refuse_cpu(self, change, message, cell=("VST3", 48000, 128, 1)):
        entry, = self.cpu_collection(change, cell, cells=[cell])
        with self.assertRaisesRegex(ValueError, message):
            gate.verify(self.approved, entry)

    def test_a_cpu_release_needs_exactly_ten_tests(self):
        self.assertEqual(gate.CPU_CELLS, {(fmt, *rest) for fmt in gate.HOSTS
                                          for rest in ((48000, 128, 1), (44100, 32, 4))})
        entries = self.cpu_collection()
        result = gate.verify_collection(self.approved, entries)
        self.assertEqual((result["coverage_count"], {row["selected_path"] for row in result["receipts"]}), (10, {"cpu"}))
        for changed in (entries[1:], entries + entries[:1], entries[:-1] + entries[:1]):
            with self.assertRaises(ValueError):
                gate.verify_collection(self.approved, changed)
        extra = self.cpu_collection(cells=[("VST3", 96000, 32, 1)])
        with self.assertRaisesRegex(ValueError, "not a test of a release with A2 on the CPU"):
            gate.verify(self.approved, extra[0])

    def test_the_a1_recordings_are_not_the_a2_recordings(self):
        def compared(capture, reference):
            return {"method": "cpu_reference", "capture": self.recording(capture),
                    "reference": self.recording(reference), "residual_dbfs": -101, "tolerance_dbfs": -95}

        def recordings(tier, capture, reference):
            def change(receipt):
                receipt["tier_observations"][tier]["audio"] = compared("a2-live", "a2-cpu")
                receipt["a1_gpu_observation"]["audio"] = compared(capture, reference)
            return change
        for tier in ("A2Lite", "A2Full"):
            for capture, reference in (("a2-live", "a1-cpu"), ("a2-cpu", "a1-cpu"), ("a1-live", "a2-live")):
                with self.subTest(tier=tier, capture=capture, reference=reference):
                    self.refuse_cpu(recordings(tier, capture, reference), "A1 observation reuses a recording")
            entry, = self.cpu_collection(recordings(tier, "a1-live", "a1-cpu"), cells=[("VST3", 48000, 128, 1)])
            gate.verify(self.approved, entry)

    def test_a2_on_the_cpu_reports_only_the_rate_conversion_delay(self):
        for rate, block, count, wanted, values in ((48000, 128, 1, 0, (29, 768, False, 0.0, None)),
                                                   (44100, 32, 4, 29, (0, 28, 735, "29"))):
            for tier in ("A2Lite", "A2Full"):
                aax = "AAX", rate, block, count
                for value in values:
                    with self.subTest(rate=rate, tier=tier, value=value):
                        self.refuse_cpu(lambda r: r["tier_observations"][tier].update(reported_latency_samples=value),
                                        f"{tier} must report {wanted} samples", aax)
                self.refuse_cpu(lambda r: r["tier_observations"][tier].pop("reported_latency_samples"),
                                f"exact {tier}", aax)
                # The CPU sound check compares it for these formats, and Standalone shows none.
                for fmt in ("Standalone", "AU", "VST3", "CLAP"):
                    with self.subTest(rate=rate, tier=tier, fmt=fmt):
                        self.refuse_cpu(
                            lambda r: r["tier_observations"][tier].update(reported_latency_samples=wanted),
                            f"exact {tier}", (fmt, rate, block, count))
        receipt = self.observation(self.manifests["AAX"], 48000, 128, 1)
        self.add_tiers(receipt, "gpu")
        receipt["tier_observations"]["A2Lite"]["reported_latency_samples"] = 0
        del self.approved.a2_execution
        with self.assertRaisesRegex(ValueError, "exact A2Lite"):
            gate.verify(self.approved, self.entry(self.manifests["AAX"], receipt, "-gpu"))

    def test_only_standalone_with_a2_on_the_cpu_leaves_out_the_pinned_file(self):
        pinned = gate.PINNED_FIXTURE_SHA256
        for setting in ((48000, 128, 1), (44100, 32, 4)):
            self.refuse_cpu(lambda r: r.update(fixture_sha256=pinned), "leave out fixture_sha256", ("Standalone", *setting))
            for fmt in ("AU", "VST3", "CLAP", "AAX"):
                with self.subTest(fmt=fmt, setting=setting):
                    self.refuse_cpu(lambda r: r.pop("fixture_sha256"), "fixture_sha256", (fmt, *setting))
                    self.refuse_cpu(lambda r: r.update(fixture_sha256="1" * 64), "pinned stereo", (fmt, *setting))
        del self.approved.a2_execution
        receipt = self.observation(self.manifests["Standalone"], 48000, 128, 1)
        self.add_tiers(receipt, "gpu")
        gate.verify(self.approved, self.entry(self.manifests["Standalone"], receipt, "-file"))
        del receipt["fixture_sha256"]
        with self.assertRaisesRegex(ValueError, "fixture_sha256"):
            gate.verify(self.approved, self.entry(self.manifests["Standalone"], receipt, "-no-file"))

    def test_a_cpu_test_states_nothing_that_nobody_measured(self):
        for cell in (("Standalone", 48000, 128, 1), ("AAX", 44100, 32, 4)):
            with self.subTest(cell=cell):
                self.refuse_cpu(lambda r: r.update(rendered_output_sha256="2" * 64), "leave out rendered_output_sha256", cell)
                self.refuse_cpu(lambda r: r["tier_observations"]["A2Lite"].update(impulse_latency_frames=0),
                                "exact A2Lite observation fields", cell)
                self.refuse_cpu(lambda r: r.update(impulse_latency_frames=0), "states no model or delay", cell)
        # With A2 on the GPU both stay required.
        del self.approved.a2_execution
        receipt = self.observation(self.manifests["VST3"], 48000, 128, 1)
        self.add_tiers(receipt, "gpu")
        gate.verify(self.approved, self.entry(self.manifests["VST3"], receipt, "-both"))
        digest = receipt.pop("rendered_output_sha256")
        with self.assertRaisesRegex(ValueError, "rendered_output_sha256"):
            gate.verify(self.approved, self.entry(self.manifests["VST3"], receipt, "-digest"))
        receipt["rendered_output_sha256"] = digest
        del receipt["tier_observations"]["A2Full"]["impulse_latency_frames"]
        with self.assertRaisesRegex(ValueError, "exact A2Full observation fields"):
            gate.verify(self.approved, self.entry(self.manifests["VST3"], receipt, "-impulse"))

    def test_cpu_and_gpu_releases_do_not_share_live_tests(self):
        entries = self.cpu_collection(execution=None)
        with self.assertRaisesRegex(ValueError, "exactly 90"):
            gate.verify_collection(self.approved, entries)
        with self.assertRaisesRegex(ValueError, "require GPU delivery"):
            gate.verify(self.approved, entries[0])
        gpu = self.collection(cells=[("VST3", 48000, 128, 1)])
        gate.verify(self.approved, gpu[0])
        self.approved.a2_execution = "cpu"
        with self.assertRaisesRegex(ValueError, "require CPU delivery"):
            gate.verify(self.approved, gpu[0])
        with self.assertRaisesRegex(ValueError, "invalid installer receipt"):
            self.cpu_collection(execution="gpu")

    def test_a_cpu_release_ties_each_status_line_to_its_gpu_setting(self):
        source = Path(__file__).resolve().parents[2] / "native/src"
        reason = re.search(r'reason == "no_record"\)\s*return \{"([^"]+)"', (source / "A2GpuStatus.hpp").read_text())[1]
        labels = re.search(r'status.requested \? "([^"]+)" : "([^"]+)";', (source / "GpuStatusText.hpp").read_text())
        self.assertEqual(CPU_RELEASE_STATUS, {True: f"{labels[1]} · {reason}", False: f"{labels[2]} · {reason}"})
        waiting = "CPU audio · Waiting for steady 32, 64 or 128-frame audio callbacks. Using CPU."
        gpu = gate.a2_status(150, 768)
        for cell, right in ((("VST3", 48000, 128, 1), False), (("AU", 44100, 32, 4), True), (("Standalone", 44100, 32, 4), True)):
            for text in (CPU_RELEASE_STATUS[not right], gpu, waiting, "CPU audio", CPU_RELEASE_STATUS[right] + " "):
                for name in ("play_start", "restart_end"):
                    def line(receipt):
                        receipt["tier_observations"]["A2Lite"]["instances"][-1][name]["text"] = text
                    with self.subTest(cell=cell, text=text, name=name):
                        self.refuse_cpu(line, "A2 on the CPU at this GPU setting", cell)

    def test_a_cpu_release_refuses_a_gpu_result_or_path(self):
        def result(receipt):
            receipt["tier_observations"]["A2Full"]["result"] = "gpu"

        def path(receipt):
            receipt["GPU_or_CPU_path"] = "GPU"

        def eligible(receipt):
            receipt["fallback_eligibility_and_reason"]["gpu_eligible"] = True

        def no_full(receipt):
            del receipt["tier_observations"]["A2Full"]

        def no_tiers(receipt):
            del receipt["tier_observations"], receipt["a1_gpu_observation"]
            receipt.update(impulse_latency_frames=0, rendered_output_sha256="2" * 64)
        for change, message in ((result, "A2Full was gpu"), (path, "GPU"), (eligible, "GPU availability"),
                                (no_full, "exactly the A2Lite and A2Full")):
            with self.subTest(change=change.__name__):
                self.refuse_cpu(change, message)
        entries = self.cpu_collection(no_tiers)
        with self.assertRaisesRegex(ValueError, "lacks its A2Lite and A2Full"):
            gate.verify_collection(self.approved, entries)

    def test_the_one_instance_cpu_test_also_plays_a1_on_the_gpu(self):
        def edit(change):
            return lambda receipt: change(receipt["a1_gpu_observation"], receipt)
        line = "GPU audio · GPU blocks {} · Fallback {} · +{} samples"

        def three_models(a1, _):
            a1["a1_gpu_binding"] = self.a1_binding(48000, 3)
            for name, blocks in (("play_start", 10), ("play_end", 310)):
                a1[name]["text"] = line.format(blocks, 0, 1152)
        for change, message in (
                (three_models, "needs one A1 model"),
                (lambda a1, receipt: receipt.pop("a1_gpu_observation"), "A1 observation only in the one-instance"),
                (lambda a1, receipt: a1.update(result="cpu"), "one exact A1 observation"),
                (lambda a1, receipt: a1.update(extra=1), "one exact A1 observation"),
                (lambda a1, receipt: a1["play_end"].update(text="CPU audio"), "uninterrupted A1 audio"),
                (lambda a1, receipt: a1["play_end"].update(text=line.format(400, 1, 384)), "uninterrupted A1 audio"),
                (lambda a1, receipt: a1["play_end"].update(text=gate.a2_status(400, 768)), "uninterrupted A1 audio"),
                (lambda a1, receipt: a1["play_end"].update(text=line.format(400, 0, 768)), "A1 added latency"),
                (lambda a1, receipt: a1["play_end"].update(text=line.format(10, 0, 384)), "more GPU blocks"),
                (lambda a1, receipt: a1["play_end"].update(screenshot=a1["play_start"]["screenshot"]), "new screenshot"),
                (lambda a1, receipt: a1["play_end"].update(utc=a1["play_start"]["utc"]), "out of order"),
                (lambda a1, receipt: a1["play_start"].update(
                    utc=receipt["tier_observations"]["A2Full"]["instances"][0]["play_end"]["utc"]), "out of order"),
                (lambda a1, receipt: a1["play_start"].update(
                    screenshot=receipt["tier_observations"]["A2Full"]["instances"][0]["play_end"]["screenshot"]),
                 "reuses a screenshot"),
                (lambda a1, receipt: a1["a1_gpu_binding"].update(model_sha256="0" * 64), "unexpected A1 model"),
                (lambda a1, receipt: a1.update(audio={"method": "ear", "no_audible_fault": False}), "heard no fault"),
                (lambda a1, receipt: receipt.update(a1_gpu_binding=a1["a1_gpu_binding"]), "A1 observation only")):
            with self.subTest(message=message):
                self.refuse_cpu(edit(change), message)
        self.refuse_cpu(lambda receipt: receipt.update(a1_gpu_observation={}), "A1 observation only",
                        ("VST3", 44100, 32, 4))

    def test_every_combination_is_a_required_cell(self):
        self.assertEqual(gate.CELLS, set(product(gate.HOSTS, gate.RATES, gate.BLOCK_SIZES, gate.INSTANCE_COUNTS)))
        self.assertEqual(len(gate.CELLS), 90)
        self.assertEqual([gate.gpu_instance_count(fmt, 4) for fmt in ("Standalone", "AU", "VST3", "CLAP", "AAX")],
                         [1, 4, 4, 4, 4])

    def test_the_collection_requires_both_tiers_in_every_cell(self):
        entries = self.collection()

        def rewrite(index, change):
            manifest, receipt = (json.loads(Path(entries[index][name]).read_bytes())
                                 for name in ("manifest", "receipt"))
            change(receipt)
            return entries[:index] + [self.entry(manifest, receipt, f"-changed{index}")] + entries[index + 1:]

        def old(receipt):
            receipt.pop("tier_observations")
            receipt["impulse_latency_frames"] = 384
            receipt["a1_gpu_binding"] = self.a1_binding(receipt["sample_rate"], 1)
            added = receipt["a1_gpu_binding"]["gpu_added_latency_samples"]
            receipt["gpu_status_message"] = f"GPU audio · GPU blocks 32 · Fallback 0 · +{added} samples"
        with self.assertRaisesRegex(ValueError, "lacks its A2Lite and A2Full"):
            gate.verify_collection(self.approved, rewrite(7, old))
        first = json.loads(Path(entries[0]["receipt"]).read_bytes())

        def same_button(receipt):
            receipt["tier_observations"]["A2Lite"]["instances"][0]["tier_screenshot"] = (
                first["tier_observations"]["A2Lite"]["instances"][0]["tier_screenshot"])
        gate.verify_collection(self.approved, rewrite(1, same_button))

        def copy(receipt):
            receipt["tier_observations"]["A2Lite"]["instances"][0]["play_end"]["screenshot"] = (
                first["tier_observations"]["A2Lite"]["instances"][0]["play_end"]["screenshot"])
        with self.assertRaisesRegex(ValueError, "copied between release cells"):
            gate.verify_collection(self.approved, rewrite(1, copy))

        status = first["tier_observations"]["A2Full"]["instances"][0]["play_end"]["screenshot"]

        def as_button(receipt):
            receipt["tier_observations"]["A2Lite"]["instances"][0]["tier_screenshot"] = status
        for order in (entries, entries[::-1]):
            changed = rewrite(1, as_button)
            with self.assertRaisesRegex(ValueError, "reused as a tier button"):
                gate.verify_collection(self.approved, changed if order is entries else changed[::-1])

    def test_evidence_files_must_be_images_and_recordings(self):
        text = self.root / "note.txt"
        text.write_bytes(b"GPU audio")
        note = {"path": str(text), "sha256": digest(text)}
        for change in (lambda row: row.update(tier_screenshot=note),
                       lambda row: row["play_end"].update(screenshot=note),
                       lambda row: row["play_end"].update(screenshot=self.recording("sound"))):
            self.refuse("a whole PNG", lambda tiers, _: change(tiers["A2Lite"]["instances"][0]))
        for wrong in (note, self.shot("picture")):
            self.refuse("float WAV recording", lambda tiers, _: tiers["A2Lite"].update(
                audio={"method": "cpu_reference", "capture": wrong, "reference": self.recording("cpu"),
                       "residual_dbfs": -101, "tolerance_dbfs": -95}))

    def test_every_receipt_field_required(self):
        for key in gate.REQUIRED_RECEIPT_FIELDS.difference(gate.SIGNIN_FIELDS) | {"signin_record_sha256"}:
            with self.subTest(field=key), self.assertRaises(ValueError):
                gate.verify(self.approved, self.entry(self.manifest, {k: v for k, v in self.receipt.items() if k != key}))

    def test_cpu_fallback_and_gpu_availability(self):
        self.receipt.pop("a1_gpu_binding")
        self.receipt.update(GPU_or_CPU_path="CPU",
                            gpu_status_message="CPU audio · GPU preferred · Branched rigs use CPU audio")
        with self.assertRaisesRegex(ValueError, "GPU availability"):
            self.check()
        eligibility = self.receipt["fallback_eligibility_and_reason"]
        eligibility.update(gpu_eligible=False, reason="Branched rig")
        self.assertEqual(self.check()["selected_path"], "cpu")
        self.receipt["gpu_status_message"] = "CPU audio · A2 and other slimmable models use CPU audio"
        self.assertEqual(self.check()["selected_path"], "cpu")
        fallback = "CPU fallback · GPU blocks 0 · Fallback 40 · +768 samples"
        self.receipt["gpu_status_message"] = fallback
        self.assertEqual(self.check()["selected_path"], "cpu")
        for workers in ("realtime 1 · SDK fallback 0", "realtime 2 · SDK fallback 2"):
            status = fallback.replace(" · +", f" · A2 workers {workers} · +")
            for value in (status, {"path": "CPU", "message": status}):
                self.receipt["gpu_status_message"] = value
                with self.subTest(value=value), self.assertRaisesRegex(ValueError, "CPU status has unsupported detail"):
                    self.check()
        self.receipt["gpu_status_message"] = fallback
        for key in ("gpu_eligible", "eligible"):
            previous = eligibility.pop(key)
            with self.assertRaises(ValueError):
                self.check()
            eligibility[key] = previous
        self.receipt["cpu_fallback_result"] = {"status": "failed"}
        with self.assertRaises(ValueError):
            self.check()

    def test_bound_a1_delivery_covers_parallel_instances_and_serial_stages(self):
        for rate in (44100, 48000, 96000):
            for instances in (1, 4):
                for stages in (1, 3):
                    receipt = self.observation(self.manifest, rate, 128, instances)
                    receipt["a1_gpu_binding"] = self.a1_binding(rate, stages)
                    receipt["gpu_status_message"] = (
                        f"GPU audio · GPU blocks 32 · Fallback 0 · +"
                        f"{receipt['a1_gpu_binding']['gpu_added_latency_samples']} samples")
                    self.receipt = receipt
                    with self.subTest(rate=rate, instances=instances, stages=stages):
                        self.assertEqual(self.check()["selected_path"], "gpu")

    def test_bound_a1_delivery_rejects_missing_or_foreign_latency_identity(self):
        binding = self.a1_binding(48000, 1)
        self.receipt["a1_gpu_binding"] = binding
        self.receipt["gpu_status_message"] = "GPU audio · GPU blocks 32 · Fallback 0 · +384 samples"
        self.assertEqual(self.check()["selected_path"], "gpu")
        for field in ("model_sha256", "model_sample_rate", "profile", "stage_count",
                      "lead_blocks", "stage_delay_samples", "reported_pdc_samples"):
            candidate = deepcopy(binding)
            candidate.pop(field)
            with self.subTest(field=field), self.assertRaises(ValueError):
                gate.verify(self.approved, self.entry(self.manifest,
                                                      {**self.receipt, "a1_gpu_binding": candidate}))
        for candidate, status in (
                (dict(binding, model_sha256="0" * 64), "GPU audio · GPU blocks 32 · Fallback 0 · +384 samples"),
                (dict(binding, profile="A2"), "GPU audio · GPU blocks 32 · Fallback 0 · +384 samples"),
                (dict(binding, reported_pdc_samples=512), "GPU audio · GPU blocks 32 · Fallback 0 · +512 samples"),
                (binding, "GPU audio · GPU blocks 32 · Fallback 0 · +512 samples"),
        ):
            with self.subTest(candidate=candidate, status=status), self.assertRaises(ValueError):
                gate.verify(self.approved, self.entry(self.manifest,
                                                      {**self.receipt, "a1_gpu_binding": candidate,
                                                       "gpu_status_message": status}))

    def test_a1_binding_is_required_and_delivery_is_unambiguous(self):
        for change in (
                {"a1_gpu_binding": None}, {"a1_model_rate": 44100}, {"a2_model_variant": "A2Full"},
                {"model_sha256": "3" * 64}, {"gpu_status_message": "GPU audio · +384 samples"},
                {"gpu_status_message": "GPU audio · GPU blocks 20 · Fallback 1 · +384 samples"}):
            with self.subTest(change=change), self.assertRaises(ValueError):
                gate.verify(self.approved, self.entry(self.manifest, {**self.receipt, **change}))
        self.receipt.pop("a1_gpu_binding")
        with self.assertRaisesRegex(ValueError, "expected one A1"):
            self.check()

    def test_measurement_512_does_not_replace_bound_pdc(self):
        self.receipt["a1_gpu_binding"] = self.a1_binding(48000, 1)
        self.receipt["gpu_status_message"] = "GPU audio · GPU blocks 32 · Fallback 0 · +384 samples"
        self.receipt["impulse_latency_frames"] = 512
        self.assertEqual(self.check()["selected_path"], "gpu")

    def test_cpu_and_a2_receipts_keep_their_existing_paths(self):
        self.receipt.pop("a1_gpu_binding")
        self.receipt.update(GPU_or_CPU_path="CPU",
                            gpu_status_message="CPU audio · A2 and other slimmable models use CPU audio",
                            fallback_eligibility_and_reason={"eligible": True, "gpu_eligible": False,
                                                             "reason": "A2 on CPU"})
        self.assertEqual(self.check()["selected_path"], "cpu")
        self.receipt["a1_gpu_binding"] = self.a1_binding(48000, 1)
        with self.assertRaisesRegex(ValueError, "requires GPU"):
            self.check()

    def test_reject_negative_observations(self):
        for key, value in (
                ("gpu_status_message", "GPU ready · GPU blocks 0"), ("gpu_status_message", "CPU audio"),
                ("gpu_status_message", {"path": "GPU", "message": "GPU audio", "success": False}),
                ("GPU_or_CPU_path", {"path": "GPU", "selected_path": "CPU"}),
                ("grouped_deadline_and_fallback", {"deadline_met": False, "fallback": True}),
                ("grouped_instance_membership_and_sequence", {"membership": [1], "sequence": [2]}),
                ("catalog_auth_persisted", "failed"), ("state_restore_after_restart", {"status": "pending"}),
                ("explicit_logout", {"verified": False}), ("no_dialog_or_error", 1),
                ("loaded_module_sha256", "a" * 64), ("plugin_process_identity", "pid=456"),
                ("plugin_process_identity", "pid=1234 verified=false"), ("verified", False),
                ("error", "test failed"), ("result", "pending"),
                ("claims", {**self.receipt["claims"], "private_probe": True}),
                ("plugin_process_identity", "pid=1 pid=1234"), ("host", "logic"),
                ("instance_count", True), ("sample_rate", 88200), ("block_size", 1024),
                ("package_sha256", "0" * 64), ("receipt_timestamp_utc", "2099-01-01T00:00:00Z"),
                ("receipt_timestamp_utc", "2000-01-01T00:00:00Z"),
                ("render_source", "private blocking-readback probe"), ("status", "prepared_only")):
            with self.subTest(field=key, value=value), self.assertRaises(ValueError):
                gate.verify(self.approved, self.entry(self.manifest, {**self.receipt, key: value}))

    def test_a2_metadata_requires_a_verified_tier(self):
        for field in ("a2_model_id", "a2_calibration_record", "a2_calibration_record_sha256"):
            with self.subTest(field=field), self.assertRaisesRegex(ValueError, "explicit A2"):
                gate.verify(self.approved, self.entry(self.manifest, {**self.receipt, field: "stale"}))
        self.receipt.pop("a1_gpu_binding")
        self.receipt.update(GPU_or_CPU_path="CPU", gpu_status_message="CPU audio",
                            fallback_eligibility_and_reason={"eligible": True, "gpu_eligible": False,
                                                             "reason": "CPU selected"})
        for field in ("a2_model_id", "a2_calibration_record", "model_sha256"):
            with self.subTest(field=field), self.assertRaises(ValueError):
                gate.verify(self.approved, self.entry(self.manifest, {**self.receipt, field: "1" * 64}))

    def test_single_a2_requires_verified_calibration_and_exact_child(self):
        first = self.collection("A2Full")[0]
        args = [part for key, val in first.items() for part in ("--" + key.replace("_", "-"), val)]
        with self.assertRaisesRegex(SystemExit, "verified tier"):
            self.cli(*args)
        with self.assertRaisesRegex(SystemExit, "explicit tier"):
            self.cli(*args, *self.calibration_args())
        self.assertTrue(self.cli(*args, "--a2-tier", "A2Full", *self.calibration_args())["realtime_a2_claim"])
        receipt = json.loads(Path(first["receipt"]).read_bytes())
        for field, value in (("a2_model_id", None), ("model_sha256", "1" * 64),
                             ("a2_model_id", gate.A2_MODEL_IDS["A2Lite"]),
                             ("a2_calibration_record_sha256", "f" * 64), ("a2_model_variant", "A1"),
                             ("a2_execution_mode", "blocking_readback"), ("render_source", "probe"),
                             ("a2_realtime_basis", "diagnostic")):
            first["receipt_sha256"] = save(Path(first["receipt"]), {**receipt, field: value})
            with self.subTest(field=field), self.assertRaises(ValueError):
                gate.verify(self.approved, first, a2_tier="A2Full", evidence=self.args)

    def test_contradictory_failure_or_probe_fields_cannot_become_live_evidence(self):
        for key, value in (
                ("failed", True), ("cpu_fallback_result", {"passed": True, "failed": True}),
                ("grouped_deadline_and_fallback", {"deadline_met": True,
                                                    "fallback": {"passed": True, "failure": "timeout"}}),
                ("a2_execution_mode", "private_blocking_readback"), ("a2_realtime_basis", "diagnostic"),
                ("gpu_status_message", "GPU + CPU fallback · GPU blocks 0 · Fallback 12 · +384 samples")):
            with self.subTest(field=key), self.assertRaises(ValueError):
                gate.verify(self.approved, self.entry(self.manifest, {**self.receipt, key: value}))

    def test_a2_strict_observations_allow_only_exact_success_forms(self):
        item = self.collection("A2Lite", cells=[("VST3", 96000, 32, 4)])[0]
        original = json.loads(Path(item["receipt"]).read_bytes())
        for name in sorted(STRICT_OBSERVATIONS.difference(gate.SIGNIN_FIELDS)):
            for value in (True, {"passed": True}):
                changed = self.changed_item(item, "receipt", {**original, name: value})
                with self.subTest(name=name, value=value):
                    result = gate.verify(self.approved, changed, a2_tier="A2Lite", evidence=self.args)
                    self.assertEqual(result["mechanical_schema_check"], "passed")
            changed = self.changed_item(item, "receipt",
                                        {**original, name: {"passed": True, "deadline_met": False}})
            with self.subTest(name=name, value="contradictory extra"), \
                    self.assertRaisesRegex(ValueError, f"exact successful A2 {name}"):
                gate.verify(self.approved, changed, a2_tier="A2Lite", evidence=self.args)

        entries = self.collection("A2Lite")
        target = entries[0]
        receipt = json.loads(Path(target["receipt"]).read_bytes())
        for field, value in (("deadline_met", False), ("fallback_blocks", 2), ("protected_blocks", 1)):
            bad = self.changed_item(target, "receipt", {
                **receipt, "audio_render_result": {"passed": True, field: value},
            })
            with self.subTest(field=field, scope="single"), self.assertRaisesRegex(
                    ValueError, "exact successful A2 audio_render_result"):
                gate.verify(self.approved, bad, a2_tier="A2Lite", evidence=self.args)
            with self.subTest(field=field, scope="collection"), self.assertRaisesRegex(
                    ValueError, "exact successful A2 audio_render_result"):
                gate.verify_collection(self.approved, [bad] + entries[1:],
                                       a2_tier="A2Lite", evidence=self.args)

    def test_a2_group_ids_use_normalized_scalars_in_single_and_collection(self):
        field = "grouped_instance_membership_and_sequence"
        item = self.collection("A2Lite", cells=[("VST3", 96000, 32, 4)])[0]
        original = json.loads(Path(item["receipt"]).read_bytes())
        padded = {"membership": ["01", "02", "03", "04"],
                  "sequence": ["01", "02", "03", "04"]}
        changed = self.changed_item(item, "receipt", {**original, field: padded})
        self.assertEqual(gate.verify(self.approved, changed, a2_tier="A2Lite", evidence=self.args)
                         ["mechanical_schema_check"], "passed")

        entries = self.collection("A2Lite")
        target_index = next(index for index, entry in enumerate(entries)
                            if json.loads(Path(entry["receipt"]).read_bytes())["instance_count"] == 4)
        target = entries[target_index]
        receipt = json.loads(Path(target["receipt"]).read_bytes())
        padded_item = self.changed_item(target, "receipt", {**receipt, field: padded})
        collection = [padded_item] + entries[:target_index] + entries[target_index + 1:]
        self.assertEqual(gate.verify_collection(self.approved, collection,
                                                a2_tier="A2Lite", evidence=self.args)
                         ["mechanical_collection_check"], "passed")

        invalid = (
            ("duplicate", {"membership": ["1", "2", "03", "3"],
                           "sequence": ["1", "2", "03", "3"]}),
            ("reordered", {"membership": ["1", "2", "3", "4"],
                            "sequence": ["1", "2", "4", "3"]}),
            ("object", {"membership": [{"id": 1}, {"id": 2}, {"id": 3}, {"id": 4}],
                         "sequence": [{"id": 1}, {"id": 2}, {"id": 3}, {"id": 4}]}),
        )
        for label, group in invalid:
            bad = self.changed_item(target, "receipt", {**receipt, field: group})
            with self.subTest(scope="single", mutation=label), self.assertRaises(ValueError):
                gate.verify(self.approved, bad, a2_tier="A2Lite", evidence=self.args)
            collection = [bad] + entries[:target_index] + entries[target_index + 1:]
            with self.subTest(scope="collection", mutation=label), self.assertRaises(ValueError):
                gate.verify_collection(self.approved, collection,
                                       a2_tier="A2Lite", evidence=self.args)

    def test_probes_and_incomplete_observations_never_satisfy_live_host_check(self):
        for key in ("diagnostic_only", "private_probe", "diagnostic_probe", "blocking_readback", "prepared_only"):
            for invalid in (True, None, 0, "false"):
                with self.subTest(field=key, value=invalid), self.assertRaises(ValueError):
                    gate.verify(self.approved, self.entry(self.manifest, {**self.receipt, key: invalid}))

    def test_matrix_must_match_full_release_contract(self):
        for key in ("sample_rates_hz", "block_sizes", "instances", "host_formats", "required_receipts"):
            for change in ("truncate", "duplicate"):
                manifest = deepcopy(self.manifest)
                values = manifest["matrix"][key]
                values[-1:] = [] if change == "truncate" else [values[0]]
                with self.subTest(field=key, change=change), self.assertRaises(ValueError):
                    gate.verify(self.approved, self.entry(manifest, self.receipt))
        self.manifest["matrix"]["host_formats"][0]["rates_hz"] = [48000]
        with self.assertRaisesRegex(ValueError, "host rates"):
            self.check()

    def test_manifest_host_version_and_fixture_are_measured(self):
        for path in (self.fixture, self.hosts["reaper"] / "Contents/Info.plist"):
            original = path.read_bytes()
            path.write_bytes(original.replace(b"7.86", b"9.99") if path.suffix == ".plist" else b"wrong")
            with self.subTest(path=path), self.assertRaises(ValueError):
                self.check()
            path.write_bytes(original)

    def test_loaded_module_is_format_executable(self):
        self.receipt["loaded_module_identity"]["module_path"] = str(self.bundle / "Contents/Info.plist")
        self.receipt["loaded_module_sha256"] = digest(self.bundle / "Contents/Info.plist")
        with self.assertRaisesRegex(ValueError, "exact format executable"):
            self.check()

    def test_same_bytes_at_another_path_or_wrong_signing_inventory_fail(self):
        with mock.patch.dict(gate.INSTALLED, {"VST3": self.root / "different" / self.bundle.name}):
            with self.assertRaisesRegex(ValueError, "installed bundle path"):
                self.check()
        for authority in (None, "Apple Development: Synthetic (AAAAAAAAAA)",
                          "Developer ID Application: Synthetic (BBBBBBBBBB)"):
            self.manifest["provenance"]["codesign_identity"] = authority
            with self.subTest(authority=authority), self.assertRaisesRegex(ValueError, "signing inventory"):
                self.check()

    def test_changed_bundle_or_dirty_build_fails_even_with_updated_inventory(self):
        record = self.bundle / "Contents/Resources/pulp-build-info.json"
        data = json.loads(record.read_bytes())
        data["product"]["source_git_dirty"] = True
        save(record, data)
        with self.assertRaisesRegex(ValueError, "bundle SHA-256 mismatch"):
            self.check()
        self.manifest["plugin"]["sha256"] = gate.bundle_sha256(self.bundle)
        self.receipt = self.observation(self.manifest, 48000, 128, 1)
        with self.assertRaisesRegex(ValueError, "pinned installer payload"):
            self.check()

    def test_bundle_is_remeasured_after_module(self):
        original = gate.read_regular_file

        def replace(path, *args):
            result = original(path, *args)
            if path == self.module:
                (self.bundle / "changed").write_bytes(b"changed")
            return result

        with mock.patch.object(gate, "read_regular_file", side_effect=replace):
            with self.assertRaisesRegex(ValueError, "bundle changed"):
                self.check()

    def test_json_paths_must_be_unique_regular_files(self):
        duplicate = self.root / "duplicate"
        duplicate.write_bytes(b'{"key": 1, "key": 2}')
        with self.assertRaisesRegex(ValueError, "duplicate"):
            gate.read_json(duplicate)
        link = self.root / "symlink"
        link.symlink_to(duplicate)
        fifo = self.root / "fifo"
        os.mkfifo(fifo)
        hardlink = self.root / "hardlink"
        os.link(self.approval_path, hardlink)
        for path in (fifo, link, hardlink):
            with self.subTest(path=path), self.assertRaisesRegex(ValueError, "single-link"):
                gate.read_json(path)

    def calibration_args(self):
        return ("--a2-calibration-receipt", str(self.args.a2_calibration_receipt),
                "--a2-timing-manifest", str(self.args.a2_timing_manifest),
                "--a2-calibration-provider-build", self.args.a2_calibration_provider_build)

    @staticmethod
    def capture(receipt, callbacks):
        capture = {key: receipt[key] for key in (
            "package_sha256", "plugin_bundle_sha256", "loaded_module_sha256", "host", "format",
            "sample_rate", "block_size", "instance_count", "a2_session_id", "fixture_sha256",
            "model_sha256", "a2_model_variant", "a2_model_id", "a2_calibration_record",
            "a2_calibration_record_sha256", "reported_pdc_samples", "rendered_output_sha256")}
        loaded = receipt["loaded_module_identity"]
        block = receipt["block_size"]
        epoch = 10_000_000_000
        schedule = [epoch + i * block * 1_000_000_000 // receipt["sample_rate"] for i in range(callbacks)]
        capture.update(schema="tone3000.live-a2-capture.v1", process_id=loaded["process_id"],
                       module_path=loaded["module_path"], callback_count=callbacks,
                       frames=callbacks * block, monotonic_epoch_ns=epoch, lanes=[])
        for binding, lane in zip(receipt["a2_instance_bindings"], receipt["a2_lane_evidence"]):
            offset = binding["index"] * 20_000
            capture["lanes"].append(dict(
                index=binding["index"], group_identity=binding["group_identity"],
                selected_child_index=binding["selected_child_index"], model_id=binding["model_id"],
                excitation_sha256=lane["excitation_sha256"], output_sha256=lane["output_sha256"],
                initial_gpu_blocks=32, final_gpu_blocks=lane["gpu_blocks"], protected_blocks=0,
                gpu_status=lane["gpu_status"], added_latency_samples=lane["added_latency_samples"],
                deadline_met=lane["deadline_met"], fallback_blocks=lane["fallback_blocks"],
                scheduled_deadline_misses=0, callback_overruns=0,
                callbacks=[dict(index=i, frames=block, scheduled_start_ns=start, actual_start_ns=start + offset + i,
                                start_delay_ns=offset + i, execution_ns=10000 + i)
                           for i, start in enumerate(schedule)]))
        return capture

    def collection(self, tier=None, inputs=None, *, cells=None, version=installer.VERSION):
        if not hasattr(self, "manifests"):
            self.manifests = {fmt: self.manifest if fmt == "VST3" else self.inventory(fmt)
                              for fmt in gate.HOSTS}
        manifests = self.manifests
        if tier is not None and not hasattr(self, "records"):
            self.args = SimpleNamespace(**self.approval)
            self.prepare_calibration(gate.INSTALLED, inputs)
            self.write_receipt()
            for fmt, manifest in manifests.items():
                manifest["plugin"]["sha256"] = gate.bundle_sha256(gate.INSTALLED[fmt])
            self.approval.update(a2_release_pair=self.A2_PAIR,
                                 a2_calibration_receipt_sha256=self.args.a2_calibration_receipt_sha256,
                                 a2_timing_manifest_sha256=self.args.a2_timing_manifest_sha256)
        self.approval["pace_verified_aax_sha256"] = manifests["AAX"]["plugin"]["sha256"]
        self.approval["bundle_sha256_by_format"] = {
            fmt: manifest["plugin"]["sha256"] for fmt, manifest in manifests.items()
        }
        self.pin = save(self.approval_path, self.approval)
        self.approved = gate.read_installer(self.approval_path, self.pin, release_version=version)
        entries = []
        for i, (fmt, rate, block, count) in enumerate(sorted(gate.CELLS if cells is None else cells)):
            receipt = self.observation(manifests[fmt], rate, block, count)
            if tier is not None:
                session = f"synthetic-{tier}-{fmt}-{rate}-{block}-{count}"

                def audio_hash(label):
                    return hashlib.sha256(f"{session}-{label}".encode()).hexdigest()

                receipt.pop("a1_gpu_binding")
                receipt["claims"]["realtime_a2"] = True
                record = self.A2_PAIR[0 if tier == "A2Lite" else 1]
                added = {44100: 706, 48000: 768, 96000: 1536}[rate]
                callbacks = 147 if rate == 44100 else 16
                blocks = 32 + callbacks * block * 48000 // (rate * 128)
                status = gate.a2_status(blocks, added)
                receipt.update(model_sha256=gate.A2_MODEL_SHA256, a2_model_variant=tier,
                               a2_session_id=session, rendered_output_sha256=audio_hash("output-0" if (fmt, receipt["instance_count"]) == ("Standalone", 4) else "mix"),
                               reported_pdc_samples={44100: 735, 48000: 768, 96000: 1612}[rate],
                               a2_model_id=gate.A2_MODEL_IDS[tier], a2_calibration_record=record,
                               a2_calibration_record_sha256=hashlib.sha256(self.records[record]).hexdigest(),
                               a2_realtime_basis="live_host_observation",
                               a2_execution_mode="live_realtime_host",
                               render_source="live_realtime_host",
                               gpu_status_message=status,
                               a2_nam={"path": str(self.a2_nam_path), "sha256": self.a2_nam_sha256},
                               a2_instance_bindings=[
                                   {"index": lane, "group_identity": str(lane + 1),
                                    "serialized_model_sha256": self.a2_nam_sha256,
                                    "active_a2_gpu_stages": 1,
                                    "selected_child_index": 0 if tier == "A2Lite" else 1,
                                    "model_id": gate.A2_MODEL_IDS[tier]}
                                   for lane in range(receipt["instance_count"])],
                               a2_lane_evidence=[
                                   {"index": lane, "group_identity": str(lane + 1),
                                    "excitation_sha256": audio_hash(f"input-{lane}"),
                                    "output_sha256": audio_hash(f"output-{lane}"),
                                    "gpu_status": status,
                                    "added_latency_samples": added, "fallback_blocks": 0,
                                    "gpu_blocks": blocks, "deadline_met": True}
                                   for lane in range(receipt["instance_count"])])
            else:
                self.add_tiers(receipt, f"{i}")
            item = self.entry(manifests[fmt], receipt, f"{tier or ''}{i}")
            if tier is not None:
                path = self.root / f"capture-{tier}-{i}.json"
                item.update(a2_capture=str(path), a2_capture_sha256=save(path, self.capture(receipt, callbacks)))
            entries.append(item)
        return entries

    def test_complete_collection_cli_and_missing_or_duplicate_cells(self):
        entries = self.collection()
        path = self.root / "collection.json"
        pin = save(path, entries)
        result = self.cli("--collection", str(path), "--collection-sha256", pin)
        self.assertEqual(result["mechanical_collection_check"], "passed")
        self.assertEqual(result["coverage_count"], 90)
        self.assertFalse(any(item["realtime_a2_claim"] for item in result["receipts"]))
        self.assertEqual(result["collection_sha256"], pin)
        with self.assertRaisesRegex(SystemExit, "SHA-256 mismatch"):
            self.cli("--collection", str(path), "--collection-sha256", "a" * 64)
        # No whole rate, buffer size, instance count or format may be left out either.
        without = [[entry for cell, entry in zip(sorted(gate.CELLS), entries) if cell[axis] != value]
                   for axis, value in enumerate(("AAX", 96000, 128, 4))]
        for reduced in (entries[:2], entries[:-1], entries + entries[:1], [entries[0]] + entries[:-1], *without):
            with self.subTest(count=len(reduced)), self.assertRaisesRegex(ValueError, "cells|duplicate"):
                gate.verify_collection(self.approved, reduced)

    def test_publication_takes_only_the_passing_collection_of_this_package(self):
        path = self.root / "live.json"
        pin = save(path, self.collection())
        args = SimpleNamespace(receipt=self.approval_path, receipt_sha256=self.pin,
                               live_collection=path, live_collection_sha256=pin)
        self.assertEqual(publication.verify_live_cells(args), pin)
        for change, message in ((dict(live_collection_sha256="a" * 64), "SHA-256 mismatch"),
                                (dict(live_collection_sha256=None), "")):
            with self.subTest(change=change), self.assertRaisesRegex((ValueError, TypeError), message):
                publication.verify_live_cells(SimpleNamespace(**{**vars(args), **change}))
        for key, value, message in (("package_sha256", "b" * 64, "package SHA-256"),
                                    ("source", "9" * 40, "provenance source_commit")):
            args.receipt_sha256 = save(self.approval_path, {**self.approval, key: value})
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, message):
                publication.verify_live_cells(args)
        args.receipt_sha256 = save(self.approval_path, self.approval)
        args.live_collection_sha256 = save(path, json.loads(path.read_bytes())[:-1])
        with self.assertRaisesRegex(ValueError, "release cells"):
            publication.verify_live_cells(args)

    def test_a2_tier_collection_covers_each_tier_with_the_same_installer_pair(self):
        for tier in ("A2Lite", "A2Full"):
            with self.subTest(tier=tier):
                entries = self.collection(tier)
                path = self.root / (tier + "-collection.json")
                pin = save(path, entries)
                result = self.cli("--collection", str(path), "--collection-sha256", pin,
                                  "--a2-tier", tier, *self.calibration_args())
                self.assertEqual(result["a2_coverage_check"], "passed")
                self.assertEqual(result["a2_tier"], tier)
                self.assertEqual(result["a2_release_pair"], {"A2Lite": self.A2_PAIR[0],
                                                               "A2Full": self.A2_PAIR[1]})
                self.assertEqual(result["a2_evidence"], "live_host_receipts")
                self.assertEqual(result["a2_model_sha256"], gate.A2_MODEL_SHA256)
                self.assertEqual(result["a2_model_id"], gate.A2_MODEL_IDS[tier])
                self.assertEqual(result["coverage_count"], 90)

    def test_a2_reads_the_pinned_nam_at_the_external_boundary(self):
        first = self.collection("A2Lite")[0]
        with mock.patch.object(gate, "read_a2_nam", wraps=gate.read_a2_nam) as reader:
            gate.verify(self.approved, first, a2_tier="A2Lite", evidence=self.args)
        reader.assert_called_once_with(self.a2_nam_path, self.a2_nam_sha256)

    def changed_item(self, item, key, data):
        path = self.root / f"changed-{key}.json"
        return {**item, key: str(path), key + "_sha256": save(path, data)}

    def test_v005_standalone_a2_requires_four_processors_in_one_process(self):
        self.select_successor()
        # Leave setUp's synthetic v0.0.4 VST3 intact and prepare all five v0.0.5 products.
        gate.INSTALLED["VST3"] = self.root / "v005" / self.bundle.name
        self.manifests = {fmt: self.inventory(fmt, version="0.0.5") for fmt in gate.HOSTS}
        cells = [("Standalone", 96000, 32, 1), ("Standalone", 96000, 32, 4), ("VST3", 96000, 32, 4)]
        for tier in ("A2Lite", "A2Full"):
            single, item, plugin = self.collection(tier, cells=cells, version="0.0.5")
            verify = partial(gate.verify, self.approved, a2_tier=tier, evidence=self.args)
            with self.subTest(tier=tier, case="unchanged layouts"):
                # These short identity fixtures must clear the layout checks,
                # then stop at the missing raw evidence. Full replay uses real
                # windows in test_live_a2_quad_replay.
                for valid_layout in (single, plugin):
                    with self.assertRaisesRegex(ValueError, "raw lane pins"):
                        verify(valid_layout)
            for name, unchanged in (("one Standalone", single), ("four VST3", plugin)):
                # Additional identity fields belong only to explicit four-lane Standalone.
                for key, array, reason in (("receipt", "a2_instance_bindings", "one stage per instance"),
                                           ("a2_capture", "lanes", "exact A2 capture lane")):
                    data = json.loads(Path(unchanged[key]).read_bytes())
                    for index, row in enumerate(data[array]):
                        row.update(process_id=123, processor_id=index + 1)
                    with self.subTest(tier=tier, case=name, extra=key), self.assertRaisesRegex(ValueError, reason):
                        verify(self.changed_item(unchanged, key, data))
            # Four group labels and one top-level PID alone cannot establish ownership.
            with self.subTest(tier=tier, case="unbound"), self.assertRaisesRegex(ValueError, "loaded app process"):
                verify(item)
            receipt = json.loads(Path(item["receipt"]).read_bytes())
            capture = json.loads(Path(item["a2_capture"]).read_bytes())
            owner = receipt["loaded_module_identity"]["process_id"]
            for index, (binding, lane) in enumerate(zip(receipt["a2_instance_bindings"], capture["lanes"])):
                for row in (binding, lane):
                    row.update(process_id=owner, processor_id=101 + index)

            def check(r, c):
                changed = self.changed_item(item, "receipt", r)
                return verify(self.changed_item(changed, "a2_capture", c))

            with self.subTest(tier=tier, case="one owner"):
                gate.live_a2_capture.verify(capture, receipt, require_processor_ids=True)
                with self.assertRaisesRegex(ValueError, "raw lane pins"):
                    check(receipt, capture)
            for field, values, reason in (
                    ("process_id", range(owner, owner + 4), "loaded app process"),
                    ("process_id", [owner + 1] * 4, "loaded app process"),
                    ("process_id", [owner] * 3 + [float(owner)], "loaded app process"),
                    ("processor_id", [101, 102, 103, 101], "distinct positive processor IDs"),
                    ("processor_id", [101, 102, 103, True], "distinct positive processor IDs"),
                    ("processor_id", [101, 102, 103, 0], "distinct positive processor IDs")):
                r, c = deepcopy(receipt), deepcopy(capture)
                for binding, lane, value in zip(r["a2_instance_bindings"], c["lanes"], values):
                    binding[field] = lane[field] = value
                with self.subTest(tier=tier, field=field, values=values), self.assertRaisesRegex(ValueError, reason):
                    check(r, c)

            # The heard lane is fixed at 0: a rendered output equal to lane 1, 2 or 3 is refused, and lane 0's passes.
            for heard in (1, 2, 3):
                r, c = deepcopy(receipt), deepcopy(capture)
                r["rendered_output_sha256"] = c["rendered_output_sha256"] = r["a2_lane_evidence"][heard]["output_sha256"]
                with self.subTest(tier=tier, heard=heard), self.assertRaisesRegex(ValueError, "heard lane 0"):
                    check(r, c)
            self.assertEqual(receipt["rendered_output_sha256"], receipt["a2_lane_evidence"][0]["output_sha256"])

            # Even when the receipt and capture agree, each processor needs its own audio and GPU delivery.
            first = capture["lanes"][0]
            for field, value, reason in (
                    ("excitation_sha256", first["excitation_sha256"], "distinct lane output"),
                    ("output_sha256", first["output_sha256"], "distinct lane output"),
                    ("output_sha256", first["excitation_sha256"], "distinct lane output"),
                    ("fallback_blocks", 1, "fallback delivery")):
                r, c = deepcopy(receipt), deepcopy(capture)
                r["a2_lane_evidence"][3][field] = c["lanes"][3][field] = value
                with self.subTest(tier=tier, field=field, value=value), self.assertRaisesRegex(ValueError, reason):
                    check(r, c)

            def separate_window(lane):
                # Still valid on its own, but a second after the other processors played.
                for callback in lane["callbacks"]:
                    callback["scheduled_start_ns"] += 1_000_000_000
                    callback["actual_start_ns"] += 1_000_000_000

            for case, mutate, reason in (
                    ("missing owner", lambda lane: lane.pop("process_id"), "exact A2 capture lane"),
                    ("other owner", lambda lane: lane.update(process_id=owner + 1), "mismatch for process_id"),
                    ("missing processor", lambda lane: lane.pop("processor_id"), "exact A2 capture lane"),
                    ("other processor", lambda lane: lane.update(processor_id=105), "mismatch for processor_id"),
                    ("short delivery", lambda lane: lane.update(initial_gpu_blocks=33), "GPU delivery"),
                    ("separate window", separate_window, "scheduled_start_ns"),
                    ("late", lambda lane: lane["callbacks"][-1].update(execution_ns=333334), "deadline")):
                changed = deepcopy(capture)
                mutate(changed["lanes"][3])
                with self.subTest(tier=tier, case=case), self.assertRaisesRegex(ValueError, reason):
                    check(receipt, changed)

    def test_a2_capture_requires_one_independent_pinned_read(self):
        item = self.collection("A2Lite", cells=[("VST3", 96000, 32, 4)])[0]
        check = partial(gate.verify, self.approved, a2_tier="A2Lite", evidence=self.args)
        path = Path(item["a2_capture"])
        with mock.patch.object(gate, "read_json", wraps=gate.read_json) as reader:
            result = check(item)
        self.assertEqual(result["a2_capture_sha256"], item["a2_capture_sha256"])
        self.assertEqual([call for call in reader.call_args_list if call.args[0] == path],
                         [mock.call(path, item["a2_capture_sha256"], role="a2_capture")])
        with self.assertRaisesRegex(ValueError, "cell input fields"):
            check(dict(item, a2_tier="A2Full"))
        receipt = json.loads(Path(item["receipt"]).read_bytes())
        with self.assertRaisesRegex(ValueError, "unexpected A2 receipt fields"):
            check(self.changed_item(item, "receipt", dict(receipt, a2_capture_sha256=item["a2_capture_sha256"])))
        for key in ("a2_capture", "a2_capture_sha256"):
            reduced = item.copy()
            reduced.pop(key)
            args = [part for k, val in reduced.items() for part in ("--" + k.replace("_", "-"), val)]
            with self.subTest(key=key), self.assertRaisesRegex(SystemExit, "a2_capture"):
                self.cli(*args, "--a2-tier", "A2Lite", *self.calibration_args())
        with self.assertRaisesRegex(SystemExit, "cannot mix"):
            self.cli("--collection", "unused", "--a2-capture", str(path))
        ordinary = self.collection(cells=[("VST3", 96000, 32, 4)])[0]
        with self.assertRaisesRegex(ValueError, "explicit A2 tier"):
            gate.verify(self.approved, dict(ordinary, a2_capture=str(path)))
        path.write_bytes(path.read_bytes() + b" ")
        with self.assertRaisesRegex(ValueError, "SHA-256 mismatch"):
            check(item)

    def test_a2_collections_reject_swaps_partial_delivery_and_contradictions(self):
        for tier in ("A2Lite", "A2Full"):
            entries = self.collection(tier)
            item = entries.pop(sorted(gate.CELLS).index(("VST3", 96000, 32, 4)))
            original = json.loads(Path(item["receipt"]).read_bytes())
            opposite = "A2Lite" if tier == "A2Full" else "A2Full"
            other = dict(selected_child_index=int(opposite == "A2Full"), model_id=gate.A2_MODEL_IDS[opposite])
            group = "grouped_instance_membership_and_sequence"
            deadline = "grouped_deadline_and_fallback"

            def swap(receipt):
                a, b = receipt["a2_lane_evidence"][1:3]
                a["output_sha256"], b["output_sha256"] = b["output_sha256"], a["output_sha256"]

            for label, mutate in (
                    ("output swap", swap),
                    ("wrong input", lambda r: r["a2_lane_evidence"][2].update(excitation_sha256="e" * 64)),
                    ("one block", lambda r: r["a2_lane_evidence"][3].update(
                        gpu_blocks=1, gpu_status=gate.a2_status(1, 1536))),
                    ("zero mix", lambda r: r.update(rendered_output_sha256="0" * 64)),
                    ("stale session", lambda r: r.update(a2_session_id="other")),
                    ("tier", lambda r: r.update(a2_tier=opposite)),
                    ("alias", lambda r: r.update(tier=opposite, **other)),
                    ("membership", lambda r: r[group]["membership"].__setitem__(3, dict(id=4, **other))),
                    ("sequence", lambda r: r[group]["sequence"].__setitem__(3, dict(id=4, **other))),
                    ("members alias", lambda r: r[group].update(members=[4, 3, 2, 1])),
                    ("miss", lambda r: r[deadline].update(scheduled_deadline_misses=1)),
                    ("overrun", lambda r: r[deadline].update(callback_overruns=1)),
                    ("delay", lambda r: r[deadline].update(max_callback_start_delay_ns=400000)),
                    ("fallback", lambda r: r[deadline].update(total_fallback_blocks=2)),
                    ("nested", lambda r: r[deadline]["fallback"].update(fallback_blocks=2)),
                    ("status alias", lambda r: r.update(gpu_status_message={
                        "message": r["gpu_status_message"], "status": "CPU audio"}))):
                changed = deepcopy(original)
                mutate(changed)
                bad = self.changed_item(item, "receipt", changed)
                with self.subTest(tier=tier, mutation=label), self.assertRaises(ValueError):
                    gate.verify_collection(self.approved, [bad] + entries, a2_tier=tier, evidence=self.args)

    def test_a2_valid_full_selection_cannot_relabel_lite_audio(self):
        cells = [("VST3", 96000, 32, 4)]
        lite, full = [self.collection(tier, cells=cells)[0] for tier in ("A2Lite", "A2Full")]
        changed = json.loads(Path(lite["receipt"]).read_bytes())
        selection = json.loads(Path(full["receipt"]).read_bytes())
        for key in ("a2_model_variant", "a2_model_id", "a2_instance_bindings",
                    "a2_calibration_record", "a2_calibration_record_sha256"):
            changed[key] = selection[key]
        with self.assertRaisesRegex(ValueError, "A2 capture mismatch"):
            gate.verify(self.approved, self.changed_item(lite, "receipt", changed),
                        a2_tier="A2Full", evidence=self.args)

    def test_a2_total_pdc_independent_of_impulse_and_parallelism(self):
        cells = [("VST3", rate, 32, count) for rate in (44100, 48000, 96000) for count in (1, 4)]
        for tier in ("A2Lite", "A2Full"):
            for item in self.collection(tier, cells=cells):
                receipt = json.loads(Path(item["receipt"]).read_bytes())
                rate, count = receipt["sample_rate"], receipt["instance_count"]
                pdc = receipt.pop("reported_pdc_samples")
                for bad in (None, True, float(pdc), A1_PDC[rate][1],
                            {44100: 499, 48000: 512, 96000: 1100}[rate], pdc * 4):
                    changed = receipt if bad is None else dict(receipt, reported_pdc_samples=bad)
                    with self.subTest(tier=tier, rate=rate, count=count, pdc=bad), \
                            self.assertRaisesRegex(ValueError, "total host PDC"):
                        gate.verify(self.approved, self.changed_item(item, "receipt", changed),
                                    a2_tier=tier, evidence=self.args)

    def test_a2_capture_bound_to_cell_and_ordered_selection(self):
        item = self.collection("A2Full", cells=[("VST3", 96000, 32, 4)])[0]
        original = json.loads(Path(item["a2_capture"]).read_bytes())
        for key, value in (
                ("package_sha256", "b" * 64), ("plugin_bundle_sha256", "c" * 64),
                ("loaded_module_sha256", "d" * 64), ("process_id", 1235), ("module_path", "other"),
                ("host", "logic"), ("format", "CLAP"), ("sample_rate", 48000), ("block_size", 64),
                ("instance_count", 1), ("a2_session_id", "other"), ("model_sha256", "e" * 64),
                ("a2_model_id", gate.A2_MODEL_IDS["A2Lite"]), ("a2_calibration_record", self.A2_PAIR[0]),
                ("a2_calibration_record_sha256", "f" * 64), ("rendered_output_sha256", "0" * 64),
                ("reported_pdc_samples", 844), ("a2_tier", "A2Lite"), ("lanes", original["lanes"][::-1])):
            changed = self.changed_item(item, "a2_capture", {**original, key: value})
            with self.subTest(field=key), self.assertRaisesRegex(ValueError, "A2 capture"):
                gate.verify(self.approved, changed, a2_tier="A2Full", evidence=self.args)

    def test_a2_lane_telemetry_must_match_in_value_and_type_on_both_sides(self):
        item = self.collection("A2Lite", cells=[("VST3", 96000, 32, 4)])[0]
        check = partial(gate.verify, self.approved, a2_tier="A2Lite", evidence=self.args)
        for source, rows in (("receipt", "a2_lane_evidence"), ("a2_capture", "lanes")):
            original = json.loads(Path(item[source]).read_bytes())
            blocks = "gpu_blocks" if source == "receipt" else "final_gpu_blocks"
            for field, value in (("gpu_status", "GPU audio"), ("added_latency_samples", 512),
                                 ("added_latency_samples", 1536.0), ("deadline_met", False),
                                 ("deadline_met", 1), ("fallback_blocks", False), (blocks, 34.0)):
                changed = deepcopy(original)
                changed[rows][3][field] = value
                with self.subTest(source=source, field=field, value=value), self.assertRaisesRegex(ValueError, "A2"):
                    check(self.changed_item(item, source, changed))

        # A valid secondary status and count still contradict the untouched capture.
        receipt = json.loads(Path(item["receipt"]).read_bytes())
        receipt["a2_lane_evidence"][3].update(
            gpu_blocks=35, gpu_status=gate.a2_status(35, 1536))
        with self.assertRaisesRegex(ValueError, "A2 capture lane 3 mismatch"):
            check(self.changed_item(item, "receipt", receipt))

    def test_a2_shared_rational_schedule_allows_staggered_starts_at_44100(self):
        item = self.collection("A2Lite", cells=[("VST3", 44100, 32, 4)])[0]
        original = json.loads(Path(item["a2_capture"]).read_bytes())
        check = partial(gate.verify, self.approved, a2_tier="A2Lite", evidence=self.args)
        check(item)
        for label, first_lane, first_callback, shift in (
                ("shared gap", 0, 73, 3_000_000_000), ("lane offset", 3, 0, 1), ("overlap", 3, 73, -1)):
            changed = deepcopy(original)
            for lane in changed["lanes"][first_lane:]:
                for row in lane["callbacks"][first_callback:]:
                    row["scheduled_start_ns"] += shift
                    row["actual_start_ns"] += shift
            with self.subTest(label=label), self.assertRaisesRegex(ValueError, "scheduled_start_ns"):
                check(self.changed_item(item, "a2_capture", changed))

        # The second interval rounds up, but its exact budget is still 725623 whole ns.
        row = original["lanes"][3]["callbacks"][1]
        row["execution_ns"] = 725623 - row["start_delay_ns"]
        check(self.changed_item(item, "a2_capture", original))
        row["execution_ns"] += 1
        with self.assertRaisesRegex(ValueError, "deadline"):
            check(self.changed_item(item, "a2_capture", original))

    def test_a2_capture_requires_complete_measured_delivery_per_lane(self):
        item = self.collection("A2Lite", cells=[("VST3", 96000, 32, 4)])[0]
        original = json.loads(Path(item["a2_capture"]).read_bytes())
        # At 96 kHz, 32 frames allow 333333 whole nanoseconds including start delay.
        row = original["lanes"][3]["callbacks"][7]
        scheduled = row["scheduled_start_ns"]
        row.update(actual_start_ns=scheduled + 1, start_delay_ns=1, execution_ns=333332)
        gate.verify(self.approved, self.changed_item(item, "a2_capture", original),
                    a2_tier="A2Lite", evidence=self.args)
        for label, mutate in (
                ("frames", lambda c, lane, trace: c.update(frames=511)),
                ("partial quantum", lambda c, lane, trace: c.update(callback_count=15, frames=480)),
                ("one quantum", lambda c, lane, trace: c.update(callback_count=8, frames=256)),
                ("selection", lambda c, lane, trace: lane.update(selected_child_index=False)),
                ("wrong child", lambda c, lane, trace: lane.update(selected_child_index=1)),
                ("wrong group", lambda c, lane, trace: lane.update(group_identity="1")),
                ("missing count", lambda c, lane, trace: lane.pop("initial_gpu_blocks")),
                ("short delivery", lambda c, lane, trace: lane.update(initial_gpu_blocks=33)),
                ("extra delivery", lambda c, lane, trace: lane.update(initial_gpu_blocks=31)),
                ("misreported", lambda c, lane, trace: lane.update(final_gpu_blocks=1)),
                ("miss", lambda c, lane, trace: lane.update(scheduled_deadline_misses=1)),
                ("overrun", lambda c, lane, trace: lane.update(callback_overruns=1)),
                ("protected", lambda c, lane, trace: lane.update(protected_blocks=1)),
                ("fallback", lambda c, lane, trace: lane.update(fallback_blocks=1)),
                ("boolean", lambda c, lane, trace: lane.update(callback_overruns=False)),
                ("absent", lambda c, lane, trace: lane.pop("protected_blocks")),
                ("flag only", lambda c, lane, trace: lane.update(callbacks=True)),
                ("truncated", lambda c, lane, trace: trace.pop()),
                ("out of order", lambda c, lane, trace: trace.reverse()),
                ("duplicate", lambda c, lane, trace: trace[7].update(index=6)),
                ("short block", lambda c, lane, trace: trace[7].update(frames=31)),
                ("epoch type", lambda c, lane, trace: c.update(monotonic_epoch_ns=float(c["monotonic_epoch_ns"]))),
                ("schedule type", lambda c, lane, trace: trace[7].update(scheduled_start_ns=float(scheduled))),
                ("start type", lambda c, lane, trace: trace[7].update(actual_start_ns=float(scheduled + 1))),
                ("actual gap", lambda c, lane, trace: trace[7].update(actual_start_ns=scheduled + 3_000_000_001)),
                ("wrong delay", lambda c, lane, trace: trace[7].update(start_delay_ns=0)),
                ("delay type", lambda c, lane, trace: trace[7].update(start_delay_ns=True)),
                ("duration type", lambda c, lane, trace: trace[7].update(execution_ns=333332.0)),
                ("negative", lambda c, lane, trace: trace[7].update(start_delay_ns=-1)),
                ("late", lambda c, lane, trace: trace[7].update(start_delay_ns=400000)),
                ("over budget", lambda c, lane, trace: trace[7].update(start_delay_ns=1, execution_ns=333333)),
                ("missing timing", lambda c, lane, trace: trace[7].pop("execution_ns")),
                ("no execution", lambda c, lane, trace: trace[7].update(execution_ns=0)),
                ("extra counter", lambda c, lane, trace: trace[7].update(fallback_blocks=1))):
            capture = deepcopy(original)
            lane = capture["lanes"][3]
            mutate(capture, lane, lane["callbacks"])
            with self.subTest(mutation=label), self.assertRaisesRegex(ValueError, "A2"):
                gate.verify(self.approved, self.changed_item(item, "a2_capture", capture),
                            a2_tier="A2Lite", evidence=self.args)

    def test_replaced_nam_is_rejected_even_if_its_child_is_unchanged(self):
        first = self.collection("A2Lite")[0]
        self.a2_nam_path.write_bytes(self.a2_nam_path.read_bytes() + b" ")
        with self.assertRaises(ValueError):
            gate.verify(self.approved, first, a2_tier="A2Lite", evidence=self.args)

    def test_a2_rejects_missing_child_binding_and_serial_or_mixed_tiers(self):
        entries = self.collection("A2Lite")
        first = next(item for item in entries
                     if json.loads(Path(item["receipt"]).read_bytes())["instance_count"] == 4)
        receipt = json.loads(Path(first["receipt"]).read_bytes())
        for mutation, message in (
                (lambda value: value["a2_instance_bindings"].pop(), "one ordered"),
                (lambda value: value["a2_instance_bindings"][0].update(selected_child_index=1),
                 "mix serialized child"),
                (lambda value: value["a2_instance_bindings"][0].update(active_a2_gpu_stages=2),
                 "serial chain")):
            changed = deepcopy(receipt)
            mutation(changed)
            item = self.entry(json.loads(Path(first["manifest"]).read_bytes()), changed, "bad-binding")
            with self.subTest(message=message), self.assertRaisesRegex(ValueError, message):
                gate.verify(self.approved, item, a2_tier="A2Lite", evidence=self.args)

    def test_a2_requires_distinct_lane_digests_delivery_delay_and_deadline(self):
        entries = self.collection("A2Lite")
        first = next(item for item in entries
                     if json.loads(Path(item["receipt"]).read_bytes())["instance_count"] == 4)
        receipt = json.loads(Path(first["receipt"]).read_bytes())
        cases = (
            (lambda value: value["a2_lane_evidence"][1].update(output_sha256=value["a2_lane_evidence"][0]["output_sha256"]),
             "distinct lane output"),
            (lambda value: value["a2_lane_evidence"][0].update(fallback_blocks=1), "fallback delivery"),
            (lambda value: value["a2_lane_evidence"][0].update(added_latency_samples=0), "mismatched GPU delay"),
            (lambda value: value["a2_lane_evidence"][0].update(deadline_met=False), "missed its deadline"),
            (lambda value: value["a2_lane_evidence"][0].update(gpu_blocks=1), "matching GPU blocks"),
            (lambda value: value["a2_lane_evidence"][0].update(group_identity="2"), "bound to its group"),
            (lambda value: value["a2_lane_evidence"][0].update(delivery={}), "exact A2 lane fields"),
            (lambda value: value["a2_instance_bindings"][0].update(selected_child_index=False), "mix serialized"),
            (lambda value: value["a2_lane_evidence"][0].update(output_sha256="0" * 64), "nonzero"),
            (lambda value: value["a2_nam"].update(sha256="8" * 64), "pinned reference NAM"),
            (lambda value: value["a2_nam"].update(path="test.nam"), "physical A2 NAM path"),
        )
        for mutation, message in cases:
            changed = deepcopy(receipt)
            mutation(changed)
            item = self.entry(json.loads(Path(first["manifest"]).read_bytes()), changed, "bad-lane")
            with self.subTest(message=message), self.assertRaisesRegex(ValueError, message):
                gate.verify(self.approved, item, a2_tier="A2Lite", evidence=self.args)

    def test_a2_rejects_a1_arbitrary_and_other_rate_latency(self):
        for tier in ("A2Lite", "A2Full"):
            entries = self.collection(tier)
            for rate, wrong in ((44100, (353, 1, 512)), (48000, (384, 1, 1024)), (96000, (768, 1, 470))):
                first = next(i for i, item in enumerate(entries)
                             if json.loads(Path(item["receipt"]).read_bytes())["sample_rate"] == rate)
                ordered = entries[first:] + entries[:first]
                path = Path(ordered[0]["receipt"])
                original = json.loads(path.read_bytes())
                for delay in wrong:
                    changed = {**original, "gpu_status_message": gate.a2_status(32, delay)}
                    ordered[0]["receipt_sha256"] = save(path, changed)
                    for check, value in ((gate.verify, ordered[0]), (gate.verify_collection, ordered)):
                        with self.subTest(tier=tier, rate=rate, delay=delay, check=check.__name__), \
                                self.assertRaisesRegex(ValueError, "A2 added latency"):
                            check(self.approved, value, a2_tier=tier, evidence=self.args)
                ordered[0]["receipt_sha256"] = save(path, original)

    def test_a2_cell_accepts_the_line_the_plugin_prints(self):
        # test-a2-adapter compares this literal with the output of describeGpuStatus().
        source = (Path(__file__).resolve().parents[2] / "native/tools/test-a2-adapter.cpp").read_text()
        printed, = re.findall(r'a2LiveStatusLine = "([^"\n]+)";', source)
        self.assertEqual(printed, gate.a2_status(40, 768))
        self.assertIsNotNone(gate.UNINTERRUPTED_A2.fullmatch(printed))

    def test_a2_cell_requires_its_own_worker_in_every_lane(self):
        good = "A2 workers realtime 1 · SDK fallback 0"
        for tier in ("A2Lite", "A2Full"):
            item = next(item for item in self.collection(tier)
                        if json.loads(Path(item["receipt"]).read_bytes())["instance_count"] == 4)
            check = partial(gate.verify, self.approved, a2_tier=tier, evidence=self.args)
            check(item)
            original = json.loads(Path(item["receipt"]).read_bytes())
            for text, message in (("A2 workers realtime 0 · SDK fallback 1", "SDK's fallback worker does not qualify"),
                                  ("A2 workers realtime 2 · SDK fallback 0", "one worker for each A2 stage"),
                                  ("A2 workers realtime 1 · SDK fallback 1", "one worker for each A2 stage"),
                                  ("A2 workers realtime 0 · SDK fallback 0", "malformed A2 worker"),
                                  ("A2 workers realtime 01 · SDK fallback 0", "malformed A2 worker"),
                                  ("SDK fallback 0 · A2 workers realtime 1", "malformed A2 worker"),
                                  ("a2 workers realtime 1 · sdk fallback 0", "malformed A2 worker"),
                                  (good + " · " + good, "malformed A2 worker"),
                                  ("A2 workers realtime 1", "malformed A2 worker"),
                                  (None, "one worker for each A2 stage")):
                for lane in (None, 0, 3):
                    changed = deepcopy(original)
                    row, key = (changed, "gpu_status_message") if lane is None else (
                        changed["a2_lane_evidence"][lane], "gpu_status")
                    row[key] = row[key].replace(" · " + good, "" if text is None else " · " + text)
                    with self.subTest(tier=tier, text=text, lane=lane), self.assertRaisesRegex(ValueError, message):
                        check(self.changed_item(item, "receipt", changed))

    def test_gpu_priming_is_not_gpu_delivery(self):
        self.check()
        delivered = self.receipt["gpu_status_message"]
        for line in ("GPU priming · pending", "GPU priming · +384 · pending",
                     delivered.replace("GPU audio", "GPU priming")):
            with self.subTest(line=line), self.assertRaisesRegex(
                    ValueError, "gpu_status_message must use a supported GPU status"):
                self.receipt["gpu_status_message"] = line
                self.check()

    def test_only_these_status_lines_qualify(self):
        # Every line describeGpuStatus() can start with, in every kind of cell,
        # with each worker detail. A new label in the source must be added here.
        source = (Path(__file__).resolve().parents[2] / "native/src/GpuStatusText.hpp").read_text()
        printed = set(re.findall(r'"((?:CPU|GPU|Audio engine|Dropout)[A-Za-z +]*)[ ·"]', source))
        labels = {"CPU audio", "GPU ready", "Audio engine unknown", "GPU selected + CPU fallback", "GPU selected",
                  "GPU + CPU fallback", "CPU fallback", "GPU audio"}
        if "previewGpuStatusText" in source:
            labels.add("GPU priming")
        self.assertEqual({item.strip() for item in printed} - {"GPU blocks", "CPU NAM", "CPU until audio restarts",
                                                               "A2 on CPU"}, labels | {"Dropouts", "Dropout"})
        a2 = self.collection("A2Full", cells=[("VST3", 48000, 32, 1)])[0]
        a2_receipt = json.loads(Path(a2["receipt"]).read_bytes())
        a1_receipt = self.observation(self.manifest, 48000, 32, 1)
        cpu_receipt = {k: v for k, v in a1_receipt.items() if k != "a1_gpu_binding"}
        cpu_receipt.update(GPU_or_CPU_path="CPU", fallback_eligibility_and_reason={
            "eligible": True, "gpu_eligible": False, "reason": "CPU selected"})
        blocks = int(re.search("GPU blocks ([0-9]+)", a2_receipt["gpu_status_message"])[1])
        passed = set()
        for label in sorted(labels | {"Dropouts 1 · CPU until audio restarts", "Dropout · CPU until audio restarts"}):
            for workers in ("", " · A2 workers realtime 1 · SDK fallback 0", " · A2 workers realtime 0 · SDK fallback 1"):
                for fallback in (0, 3):
                    for count in (0, blocks):
                        for detail in ("", " · CPU NAM 1"):
                            for added in (384, 768):
                                line = (f"{label} · GPU blocks {count} · Fallback {fallback}"
                                        + (" · Protected CPU 2" if label.startswith("Dropout") else "")
                                        + f"{workers}{detail} · +{added} samples")
                                for cell in ("A1", "A2", "CPU"):
                                    if self.qualifies(cell, line, a1_receipt, a2, a2_receipt, cpu_receipt):
                                        passed.add((cell, line))
            for line in (label, label + " · GPU preferred"):
                for workers in ("", " · A2 workers realtime 1 · SDK fallback 0"):
                    for cell in ("A1", "A2", "CPU"):
                        if self.qualifies(cell, line + workers, a1_receipt, a2, a2_receipt, cpu_receipt):
                            passed.add((cell, line + workers))
        expected = {("A1", f"GPU audio · GPU blocks {blocks} · Fallback 0 · +384 samples"),
                    ("A2", gate.a2_status(blocks, 768)),
                    ("CPU", "CPU audio"), ("CPU", "CPU audio · GPU preferred"), ("CPU", "CPU fallback")}
        expected |= {("CPU", f"CPU fallback · GPU blocks {count} · Fallback {fallback}{detail} · +{added} samples")
                     for count in (0, blocks) for fallback in (0, 3) for detail in ("", " · CPU NAM 1")
                     for added in (384, 768)}
        self.assertEqual(passed, expected)

    def qualifies(self, cell, line, a1_receipt, a2, a2_receipt, cpu_receipt):
        try:
            if cell != "A2":
                receipt = a1_receipt if cell == "A1" else cpu_receipt
                gate.verify(self.approved, self.entry(self.manifest, {**receipt, "gpu_status_message": line}))
                return True
            changed = deepcopy(a2_receipt)
            changed["gpu_status_message"] = changed["a2_lane_evidence"][0]["gpu_status"] = line
            capture = json.loads(Path(a2["a2_capture"]).read_bytes())
            capture["lanes"][0]["gpu_status"] = line
            item = self.changed_item(self.changed_item(a2, "receipt", changed), "a2_capture", capture)
            gate.verify(self.approved, item, a2_tier="A2Full", evidence=self.args)
            return True
        except ValueError:
            return False

    def test_a1_cell_cannot_name_an_a2_worker(self):
        self.receipt["gpu_status_message"] = gate.a2_status(32, 384)
        with self.assertRaisesRegex(ValueError, "uninterrupted A1"):
            self.check()

    def test_a2_tier_collection_rejects_relabeling_fallback_and_prepared_evidence(self):
        entries = self.collection("A2Lite")
        cases = (
            ("a2_model_variant", "A2Full", "model is not bound"),
            ("model_sha256", "0" * 64, "cannot be zero"),
            ("model_sha256", A1_MODEL_SHA256, "model is not bound"),
            ("a2_model_id", gate.A2_MODEL_IDS["A2Full"], "model is not bound"),
            ("a2_model_id", None, "model is not bound"),
            ("a2_calibration_record", self.A2_PAIR[1], "model is not bound"),
            ("a2_calibration_record_sha256", "1" * 64, "model is not bound"),
            ("a1_gpu_binding", self.a1_binding(48000, 1), "A1 binding"),
            ("gpu_status_message", "GPU audio · GPU blocks 0 · Fallback 0", "GPU blocks"),
            ("gpu_status_message", gate.a2_status(1, 768).replace(" · +", " · CPU NAM 1 · +"), "live GPU"),
            ("gpu_status_message", gate.a2_status(1, 768).replace("Fallback 0 · A2", "Fallback 0 · Fallback 0 · A2"),
             "live GPU"),
            ("gpu_status_message", gate.a2_status(1, 768).replace("GPU audio", "GPU audio · Fallback 1"),
             "contradictory fallback"),
            ("gpu_status_message", gate.a2_status(1, 768).removesuffix(" · +768 samples"), "malformed A2 worker"),
            ("prepared_only", True, "prepared_only"),
        )
        for key, value, message in cases:
            with self.subTest(field=key):
                item = entries[0]
                receipt = json.loads(Path(item["receipt"]).read_bytes())
                receipt[key] = value
                item = self.entry(json.loads(Path(item["manifest"]).read_bytes()), receipt, "bad-" + key)
                with self.assertRaisesRegex(ValueError, message):
                    gate.verify_collection(self.approved, [item] + entries[1:], a2_tier="A2Lite", evidence=self.args)

    def test_a2_tier_collection_requires_exact_installer_pair_and_collection_selector(self):
        entries = self.collection("A2Lite")
        for pair in (None, self.A2_PAIR[::-1], self.A2_PAIR[:1], self.A2_PAIR * 2,
                     [self.A2_PAIR[0], "Mac9,6-25A100a-full.json"],
                     ["MacBookPro18,4-26C62-lite.json", "MacBookPro18,4-26C62-full.json"]):
            with self.subTest(pair=pair), self.assertRaisesRegex(ValueError, "one model and OS build"):
                self.approved.a2_release_pair = pair
                gate.verify_collection(self.approved, entries, a2_tier="A2Lite", evidence=self.args)
        with self.assertRaisesRegex(SystemExit, "requires calibration"):
            self.cli("--a2-tier", "A2Lite")
        ordinary = self.collection()
        with self.assertRaisesRegex(ValueError, "explicit realtime"):
            gate.verify_collection(self.approved, ordinary, a2_tier="A2Lite", evidence=self.args)
        first = ordinary[0]
        receipt = json.loads(Path(first["receipt"]).read_bytes())
        receipt.pop("tier_observations")
        receipt.update(GPU_or_CPU_path="CPU", gpu_status_message="CPU audio", impulse_latency_frames=384,
                       fallback_eligibility_and_reason={"eligible": True, "gpu_eligible": False,
                                                        "reason": "CPU selected"})
        first["receipt_sha256"] = save(Path(first["receipt"]), receipt)
        with self.assertRaisesRegex(ValueError, "explicit realtime"):
            gate.verify_collection(self.approved, ordinary, a2_tier="A2Lite", evidence=self.args)

    def test_calibration_and_timing_are_rechecked_across_installed_formats(self):
        first = self.collection("A2Lite")[0]
        module = gate.INSTALLED["VST3"] / "Contents/MacOS" / installer.NAME
        resource = gate.INSTALLED["AU"] / "Contents/Resources/A2Calibration" / self.A2_PAIR[0]
        for target, data, reason in (
                (resource, self.records[self.A2_PAIR[1]], "record hash mismatch"),
                (self.args.a2_calibration_receipt, b"{}", "receipt SHA-256 mismatch"),
                (self.args.a2_timing_manifest, b"{}", "timing manifest SHA-256 mismatch"),
                (module, b"incorrect image", None)):
            original = target.read_bytes()
            try:
                target.write_bytes(data)
                with self.subTest(target=target), self.assertRaisesRegex(ValueError, reason or "."):
                    gate.verify(self.approved, first, a2_tier="A2Lite", evidence=self.args)
            finally:
                target.write_bytes(original)
        # An approved pair from another machine is refused by the reviewed-pair policy
        # (covered by the exact-pair test above). Lift that policy here, and only here, so the
        # check that the installed calibration must qualify the approved pair still runs.
        other = ["Mac9,6-25A100a-lite.json", "Mac9,6-25A100a-full.json"]
        self.approved.a2_release_pair = other
        with mock.patch.dict(stage_a2_calibration.RELEASE_A2_PAIRS, {"0.0.4": tuple(other)}), \
                mock.patch.object(stage_a2_calibration, "require_release_pair", lambda *args, **kwargs: None), \
                self.assertRaisesRegex(ValueError, "does not qualify"):
            gate.verify(self.approved, first, a2_tier="A2Lite", evidence=self.args)

    def test_incomplete_calibration_cannot_supply_a_live_pair(self):
        inputs = calibration_targets(("Mac17,7", "26C62", "full"))
        first = self.collection("A2Lite", inputs)[0]
        with self.assertRaisesRegex(ValueError, "does not qualify"):
            gate.verify(self.approved, first, a2_tier="A2Lite", evidence=self.args)

    def test_mixed_provenance_rejected_even_when_manifest_and_receipt_agree(self):
        entries = self.collection()
        first = entries[0]
        manifest = json.loads(Path(first["manifest"]).read_bytes())
        receipt = json.loads(Path(first["receipt"]).read_bytes())
        for key in ("source_commit", "pulp_source_commit", "pulp_version",
                    "pulp_sdk_archive_sha256", "vellum_archive_sha256", "vellum_version"):
            other = "1" * (40 if key.endswith("commit") else 64) if not key.endswith("version") else "3.2.1"
            manifest["provenance"][key] = receipt["provenance"][key] = other
            entries[0] = self.entry(manifest, receipt)
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, f"provenance {key}"):
                gate.verify_collection(self.approved, entries)
            manifest["provenance"][key] = receipt["provenance"][key] = self.manifest["provenance"][key]

    def test_changed_manifest_in_same_format_rejected(self):
        entries = self.collection()
        m = Path(entries[1]["manifest"])
        manifest = json.loads(m.read_bytes())
        manifest["created_utc"] = self.now
        entries[1]["manifest_sha256"] = save(m, manifest)
        entries[1]["signin_record"], entries[1]["signin_record_sha256"] = self.signin(manifest)
        receipt = json.loads(Path(entries[1]["receipt"]).read_bytes())
        receipt["signin_record_sha256"] = entries[1]["signin_record_sha256"]
        entries[1]["receipt_sha256"] = save(Path(entries[1]["receipt"]), receipt)
        with self.assertRaisesRegex(ValueError, "multiple inventories"):
            gate.verify_collection(self.approved, entries)


if __name__ == "__main__":
    unittest.main()
