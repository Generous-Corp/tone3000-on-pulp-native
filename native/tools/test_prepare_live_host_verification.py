#!/usr/bin/env python3
"""Unit tests for the prepared-only live-host receipt manifest tool."""
from __future__ import annotations

import contextlib
import hashlib
import importlib.util
import io
import json
import plistlib
import sys
import tempfile
import unittest
import wave
from pathlib import Path
from unittest import mock

MODULE_PATH = Path(__file__).with_name("prepare-live-host-verification.py")
SPEC = importlib.util.spec_from_file_location("prepare_live_host_verification", MODULE_PATH)
assert SPEC and SPEC.loader
MODULE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MODULE)


class PrepareLiveHostVerificationTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.plugin = self.root / "TONE3000.vst3"
        self.plugin.write_bytes(b"exact plugin bytes")
        self.fixture = self.root / "fixture.wav"
        with wave.open(str(self.fixture), "wb") as audio:
            audio.setnchannels(2)
            audio.setsampwidth(2)
            audio.setframerate(48000)
            audio.writeframes(b"\0\0\0\0" * 64)

    def tearDown(self):
        self.temp.cleanup()

    def test_fixture_validation_is_fail_closed_for_missing_and_malformed_files(self):
        self.assertEqual({"present": False}, MODULE.validate_fixture(self.root / "missing.wav"))
        malformed = self.root / "malformed.wav"
        malformed.write_bytes(b"not a wav")
        result = MODULE.validate_fixture(malformed)
        self.assertTrue(result["present"])
        self.assertFalse(result["readable"])
        self.assertIn("error", result)

    def test_fixture_validation_accepts_stereo_48k_nonempty_input(self):
        self.assertEqual(
            {"present": True, "readable": True, "channels": 2, "sample_rate_hz": 48000,
             "frames": 64, "valid_pinned_stereo_48k": True},
            MODULE.validate_fixture(self.fixture),
        )

    def test_hashing_and_bundle_inventory_are_deterministic(self):
        expected = hashlib.sha256(self.plugin.read_bytes()).hexdigest()
        self.assertEqual(expected, MODULE.sha256(self.plugin))
        app = self.root / "Logic Pro.app"
        info = app / "Contents/Info.plist"
        info.parent.mkdir(parents=True)
        info.write_bytes(plistlib.dumps({
            "CFBundleIdentifier": "com.apple.logic10",
            "CFBundleShortVersionString": "11.0",
            "CFBundleVersion": "1100",
        }))
        self.assertEqual(
            {"present": True, "path": str(app), "bundle_id": "com.apple.logic10",
             "version": "11.0", "build": "1100"},
            MODULE.bundle_version(app),
        )

    def test_cli_manifest_is_prepared_only_and_contains_receipt_contract(self):
        output = self.root / "manifest.json"
        argv = [
            str(MODULE_PATH), "--plugin", str(self.plugin), "--fixture", str(self.fixture),
            "--output", str(output), "--source-commit", "a" * 40,
            "--pulp-version", "1.313.0", "--vellum-version", "0.2.13",
            "--logic-path", str(self.root / "Logic Pro.app"),
            "--reaper-path", str(self.root / "REAPER.app"),
            "--pro-tools-path", str(self.root / "Pro Tools.app"),
        ]
        with contextlib.redirect_stdout(io.StringIO()), mock.patch.object(sys, "argv", argv):
            self.assertEqual(0, MODULE.main())
        manifest = json.loads(output.read_text())
        self.assertEqual("prepared_only", manifest["status"])
        self.assertEqual({"live_host_verification": False, "realtime_a2": False}, manifest["claims"])
        self.assertEqual("a" * 40, manifest["provenance"]["source_commit"])
        self.assertEqual("1.313.0", manifest["provenance"]["pulp_version"])
        self.assertEqual("0.2.13", manifest["provenance"]["vellum_version"])
        self.assertTrue(manifest["fixture"]["valid_pinned_stereo_48k"])
        for field in ("cpu_fallback_result", "gpu_status_message", "state_restore_after_restart"):
            self.assertIn(field, manifest["matrix"]["required_receipts"])


if __name__ == "__main__":
    unittest.main()

