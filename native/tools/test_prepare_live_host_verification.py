#!/usr/bin/env python3
"""Unit tests for the prepared-only live-host receipt manifest tool."""
from __future__ import annotations

import contextlib
import errno
import hashlib
import importlib.util
import io
import json
import os
import plistlib
import re
import stat
import subprocess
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
with mock.patch.object(sys, "path", [str(MODULE_PATH.parent), *sys.path]):
    SPEC.loader.exec_module(MODULE)


class PrepareLiveHostVerificationTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.plugin = self.root / "TONE3000.vst3"
        (self.plugin / "Contents").mkdir(parents=True)
        (self.plugin / "Contents" / "binary").write_bytes(b"exact plugin bytes")
        (self.plugin / "Contents").chmod(0o755)
        (self.plugin / "Contents/binary").chmod(0o755)
        self.fixture = self.root / "fixture.wav"
        with wave.open(str(self.fixture), "wb") as audio:
            audio.setnchannels(2)
            audio.setsampwidth(2)
            audio.setframerate(48000)
            audio.writeframes(b"\0\0\0\0" * 64)
        self.fixture_sha256 = hashlib.sha256(self.fixture.read_bytes()).hexdigest()

    def tearDown(self):
        self.temp.cleanup()

    def invoke(self, output, logic=None, plugin=None):
        argv = [str(MODULE_PATH), "--plugin", str(plugin or self.plugin), "--fixture", str(self.fixture),
                "--output", str(output), "--source-commit", "a" * 40, "--pulp-version", "1.313.0",
                "--pulp-source-commit", "b" * 40,
                "--pulp-sdk-archive-sha256", "c" * 64, "--vellum-version", "0.2.13",
                "--vellum-archive-sha256", "d" * 64,
                "--logic-path", str(logic or self.root / "Logic Pro.app"),
                "--reaper-path", str(self.root / "REAPER.app"),
                "--pro-tools-path", str(self.root / "Pro Tools.app")]
        with contextlib.redirect_stdout(io.StringIO()) as printed, mock.patch.object(sys, "argv", argv):
            self.assertEqual(0, MODULE.main())
        manifest = json.loads(output.read_text())
        self.assertEqual(manifest, json.loads(printed.getvalue()))
        return manifest

    def test_cli_inventory_digests_identity_and_matrix(self):
        app = self.root / "REAPER.app"
        info = app / "Contents/Info.plist"
        info.parent.mkdir(parents=True)
        info.write_bytes(plistlib.dumps({"CFBundleIdentifier": "fm.reaper",
                                        "CFBundleShortVersionString": "7.1", "CFBundleVersion": "710"}))
        signed = subprocess.CompletedProcess([], 0, "", "Authority=Developer ID Application: Unit (TEST)\n")
        with mock.patch.object(subprocess, "run", return_value=signed) as signing:
            result = self.invoke(self.root / "receipts/test.json")
        self.assertEqual(signing.call_args.args[0], ["/usr/bin/codesign", "-dvv", str(self.plugin.resolve())])
        self.assertEqual(result["status"], "prepared_only")
        self.assertEqual(result["claims"], {"live_host_verification": False, "realtime_a2": False})
        self.assertEqual(result["provenance"], {"source_commit": "a" * 40, "pulp_version": "1.313.0",
                         "pulp_source_commit": "b" * 40, "pulp_sdk_archive_sha256": "c" * 64,
                         "vellum_version": "0.2.13", "vellum_archive_sha256": "d" * 64,
                         "codesign_identity": "Developer ID Application: Unit (TEST)"})
        self.assertEqual(result["plugin"]["format"], "VST3")
        self.assertEqual(result["plugin"]["sha256"],
                         "ddf3e924c1ff92aed168a3a79af399b9df04daea256c8d085b3595dfce4d4c8e")
        self.assertEqual(result["fixture"]["sha256"], self.fixture_sha256)
        self.assertFalse(result["fixture"]["valid_pinned_stereo_48k"])
        self.assertEqual(result["hosts"]["reaper"], {"present": True, "path": str(app),
                         "bundle_id": "fm.reaper", "version": "7.1", "build": "710"})
        for host in ("logic", "pro_tools"):
            self.assertFalse(result["hosts"][host]["present"])
        matrix = result["matrix"]
        rates = [44100, 48000, 96000]
        self.assertEqual(matrix["instances"], [1, 4])
        self.assertEqual(matrix["block_sizes"], [32, 64, 128])
        self.assertEqual(matrix["sample_rates_hz"], rates)
        self.assertEqual(matrix["host_formats"], [
            {"host": host, "format": fmt, "rates_hz": rates}
            for host, fmt in (("standalone", "Standalone"), ("logic", "AU"),
                              ("reaper", "VST3"), ("reaper", "CLAP"), ("pro_tools", "AAX"))])
        expected_fields = {
            "host_version_and_build", "plugin_format_and_path", "plugin_process_identity",
            "plugin_bundle_sha256", "loaded_module_identity", "loaded_module_sha256",
            "fixture_sha256", "load_result", "audio_render_result", "receipt_timestamp_utc",
            "sample_rate", "block_size", "instance_count", "grouped_instance_membership_and_sequence",
            "catalog_auth_persisted", "explicit_logout", "GPU_or_CPU_path", "rendered_output_sha256",
            "gpu_status_message", "cpu_fallback_result", "fallback_eligibility_and_reason",
            "grouped_deadline_and_fallback", "impulse_latency_frames", "full_tail_completed",
            "state_restore_after_restart", "no_dialog_or_error", "editor_open_and_close",
            "editor_rendering_separate_from_audio", "fresh_host_restart", "model_changes",
            "sdk_pulp_vellum_archive_digests",
        }
        self.assertEqual(set(matrix["required_receipts"]), expected_fields)

    def test_separate_manifests_for_every_release_bundle(self):
        for suffix, host, fmt in ((".app", "standalone", "Standalone"), (".component", "logic", "AU"),
                                  (".vst3", "reaper", "VST3"), (".clap", "reaper", "CLAP"),
                                  (".aaxplugin", "pro_tools", "AAX")):
            with self.subTest(fmt=fmt):
                bundle = self.root / ("Preview" + suffix)
                (bundle / "Contents").mkdir(parents=True)
                (bundle / "Contents/Info.plist").write_bytes(plistlib.dumps({
                    "CFBundleIdentifier": "test." + fmt, "CFBundleShortVersionString": "0.0.4",
                    "CFBundleVersion": "4"}))
                result = self.invoke(self.root / (fmt + ".json"), plugin=bundle)
                self.assertEqual(result["plugin"], {"format": fmt, "path": str(bundle),
                                 "exists": True, "sha256": MODULE.sha256(bundle)})
                self.assertEqual(result["status"], "prepared_only")
                self.assertEqual(result["claims"], {"live_host_verification": False, "realtime_a2": False})
                self.assertEqual([row["host"] for row in result["matrix"]["host_formats"]
                                  if row["format"] == fmt], [host])
                if fmt == "Standalone":
                    self.assertEqual(result["hosts"][host], {"path": str(bundle), "present": True,
                                     "bundle_id": "test.Standalone", "version": "0.0.4", "build": "4"})
                else:
                    self.assertNotIn("standalone", result["hosts"])
                if fmt == "CLAP":
                    self.assertEqual(result["hosts"][host]["path"], str(self.root / "REAPER.app"))

    def test_new_formats_still_require_real_bundle_directories(self):
        for suffix in (".app", ".clap"):
            for kind in ("file", "link"):
                with self.subTest(suffix=suffix, kind=kind):
                    path = self.root / (kind + suffix)
                    if kind == "link":
                        path.symlink_to(self.plugin, target_is_directory=True)
                    else:
                        path.touch()
                    output = self.root / ("receipt" + suffix + ".json")
                    with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                        self.invoke(output, plugin=path)
                    self.assertFalse(output.exists())

    def test_standalone_cannot_borrow_version_from_another_app(self):
        app = self.root / "Preview.app"
        (app / "Contents").mkdir(parents=True)
        other = self.root / "unrelated.plist"
        other.write_bytes(plistlib.dumps({"CFBundleVersion": "123"}))
        (app / "Contents/Info.plist").symlink_to(other)
        result = self.invoke(self.root / "standalone.json", plugin=app)
        self.assertIn("error", result["hosts"]["standalone"])
        self.assertNotIn("build", result["hosts"]["standalone"])
        self.assertEqual(result["status"], "prepared_only")

    def test_argument_names_are_not_abbreviated(self):
        argv = [str(MODULE_PATH), "--plugin", str(self.plugin), "--fixture", str(self.fixture),
                "--output", str(self.root / "receipt.json"), "--source-comm", "a" * 40,
                "--pulp-version", "1.313.0", "--pulp-source-commit", "b" * 40,
                "--pulp-sdk-archive-sha256", "c" * 64, "--vellum-version", "0.2.13",
                "--vellum-archive-sha256", "d" * 64]
        with contextlib.redirect_stderr(io.StringIO()), mock.patch.object(sys, "argv", argv), \
                self.assertRaises(SystemExit):
            MODULE.main()
        self.assertFalse((self.root / "receipt.json").exists())

    def test_release_versions_are_strict(self):
        base = [str(MODULE_PATH), "--plugin", str(self.plugin), "--fixture", str(self.fixture),
                "--output", str(self.root / "receipt.json"), "--source-commit", "a" * 40,
                "--pulp-version", "1.313.0", "--pulp-source-commit", "b" * 40,
                "--pulp-sdk-archive-sha256", "c" * 64, "--vellum-version", "0.2.13",
                "--vellum-archive-sha256", "d" * 64]
        for option in ("--pulp-version", "--vellum-version"):
            for value in ("", "garbage", "1.2", "01.2.3", "1.2.3-01", "1.2.3-rc..1", "1.2.3+.", "v1.2.3"):
                argv = [*base]
                argv[argv.index(option) + 1] = value
                with self.subTest(option=option, value=value), contextlib.redirect_stderr(io.StringIO()), \
                        mock.patch.object(sys, "argv", argv), self.assertRaises(SystemExit):
                    MODULE.main()
                self.assertFalse((self.root / "receipt.json").exists())
        for option in ("--pulp-version", "--vellum-version"):
            argv = [*base]
            argv[argv.index(option) + 1] = "1.2.3-rc.1+build.7"
            with self.subTest(option=option, value=argv[argv.index(option) + 1]), \
                    contextlib.redirect_stderr(io.StringIO()), mock.patch.object(sys, "argv", argv):
                self.assertEqual(0, MODULE.main())
            (self.root / "receipt.json").unlink()

    def test_provenance_arguments_are_required_and_strict(self):
        base = [str(MODULE_PATH), "--plugin", str(self.plugin), "--fixture", str(self.fixture),
                "--output", str(self.root / "receipt.json"), "--source-commit", "a" * 40,
                "--pulp-version", "1.313.0", "--vellum-version", "0.2.13"]
        with contextlib.redirect_stderr(io.StringIO()), mock.patch.object(sys, "argv", base), \
                self.assertRaises(SystemExit):
            MODULE.main()
        for option, value in (("--pulp-source-commit", "z" * 40),
                              ("--pulp-sdk-archive-sha256", "c" * 63),
                              ("--vellum-archive-sha256", "d" * 63)):
            argv = [*base, "--pulp-source-commit", "b" * 40,
                    "--pulp-sdk-archive-sha256", "c" * 64,
                    "--vellum-archive-sha256", "d" * 64]
            argv[argv.index(option) + 1] = value
            with self.subTest(option=option), contextlib.redirect_stderr(io.StringIO()), \
                    mock.patch.object(sys, "argv", argv), self.assertRaises(SystemExit):
                MODULE.main()
            self.assertFalse((self.root / "receipt.json").exists())

    def test_invalid_host_metadata_does_not_abort_inventory(self):
        info = self.root / "Logic Pro.app/Contents/Info.plist"
        info.parent.mkdir(parents=True)
        for data in (b"bad plist", b"<?xml version='1.0'?><plist>", plistlib.dumps([]),
                     plistlib.dumps({"CFBundleVersion": b"bad"})):
            info.write_bytes(data)
            self.assertIn("error", MODULE.bundle_version(info.parents[1]))

    def test_failed_codesign_cannot_supply_an_identity(self):
        failure = subprocess.CompletedProcess([], 1, "", "Authority=stale\n")
        with mock.patch.object(subprocess, "run", return_value=failure):
            self.assertIsNone(MODULE.codesign_identity(self.plugin))

    def test_fingerprint_binds_names_types_modes_and_symlink_target(self):
        binary = self.plugin / "Contents/binary"
        link = self.plugin / "Contents/link"
        before = MODULE.sha256(self.plugin)
        binary.chmod(0o644)
        changed = MODULE.sha256(self.plugin)
        self.assertNotEqual(before, changed)
        link.symlink_to("binary")
        linked = MODULE.sha256(self.plugin)
        self.assertNotEqual(changed, linked)
        link.unlink()
        link.symlink_to("./binary")
        self.assertNotEqual(linked, MODULE.sha256(self.plugin))
        link.unlink()
        link.mkdir()
        self.assertNotEqual(changed, MODULE.sha256(self.plugin))

    def test_only_complete_matching_stereo_48k_is_pinned(self):
        self.assertTrue(MODULE.validate_fixture(self.fixture, self.fixture_sha256)["valid_pinned_stereo_48k"])
        self.assertFalse(MODULE.validate_fixture(self.fixture, "0" * 64)["valid_pinned_stereo_48k"])
        self.fixture.write_bytes(self.fixture.read_bytes()[:-4])
        for value in (self.fixture.read_bytes(), b"invalid"):
            self.fixture.write_bytes(value)
            result = MODULE.validate_fixture(self.fixture, hashlib.sha256(value).hexdigest())
            self.assertFalse(result["readable"])
            self.assertFalse(result["valid_pinned_stereo_48k"])
        self.fixture.unlink()
        self.assertFalse(MODULE.validate_fixture(self.fixture)["present"])

    def test_non_regular_fixture_is_never_opened(self):
        path = self.root / "pipe"
        os.mkfifo(path)
        with mock.patch.object(Path, "read_bytes", side_effect=AssertionError("read from FIFO")), \
                mock.patch.object(os, "open", side_effect=AssertionError("opened non-regular input")):
            for source in (path, self.root, self.root / "missing"):
                result = MODULE.validate_fixture(source)
                self.assertFalse(result["readable"])
                self.assertFalse(result["valid_pinned_stereo_48k"])
                self.assertIn("error", result)

    def test_fixture_leaf_symlink_is_rejected(self):
        target = self.fixture.rename(self.root / "target.wav")
        self.fixture.symlink_to(target)
        for dangling in (False, True):
            output = self.root / f"receipt-{dangling}.json"
            if dangling:
                target.unlink()
            with self.subTest(dangling=dangling), contextlib.redirect_stderr(io.StringIO()) as errors:
                with self.assertRaises(SystemExit) as rejected:
                    self.invoke(output)
                self.assertEqual(rejected.exception.code, 2)
                self.assertIn("--fixture must not be a symlink", errors.getvalue())
                self.assertFalse(output.exists())

    def test_missing_and_unreadable_fixture_inventory(self):
        self.fixture.chmod(0)
        for present in (True, False):
            if not present:
                self.fixture.unlink()
            with self.subTest(present=present):
                if present and os.access(self.fixture, os.R_OK):
                    self.skipTest("process can read mode-000 files")
                result = self.invoke(self.root / f"receipt-{present}.json")
                self.assertEqual(result["status"], "prepared_only")
                self.assertEqual(result["claims"], {"live_host_verification": False, "realtime_a2": False})
                fixture = result["fixture"]
                self.assertEqual(fixture["present"], present)
                self.assertFalse(fixture["readable"])
                self.assertFalse(fixture["valid_pinned_stereo_48k"])
                self.assertIsNone(fixture["sha256"])
                self.assertIn("Permission denied" if present else "regular WAV", fixture["error"])

    def test_fixture_path_error_names_input(self):
        alias = self.root / "alias"
        alias.symlink_to(self.root, target_is_directory=True)
        self.fixture = alias / self.fixture.name
        output = self.root / "receipt.json"
        with contextlib.redirect_stderr(io.StringIO()) as errors, self.assertRaises(SystemExit):
            self.invoke(output)
        self.assertIn(f"cannot inventory --fixture {self.fixture}", errors.getvalue())
        self.assertNotIn("invalid --output", errors.getvalue())
        self.assertFalse(output.exists())

    def test_unreadable_fixture_becoming_readable_is_rejected(self):
        output = self.root / "receipt.json"
        self.fixture.chmod(0)
        if os.access(self.fixture, os.R_OK):
            self.skipTest("process can read mode-000 files")

        def grant_read(*args):
            self.fixture.chmod(0o600)

        with mock.patch.object(MODULE, "codesign_identity", side_effect=grant_read), \
                contextlib.redirect_stderr(io.StringIO()) as errors, self.assertRaises(SystemExit):
            self.invoke(output)
        self.assertIn("fingerprint changed", errors.getvalue())
        self.assertFalse(output.exists())

    def test_readable_but_wrong_shape_fails_even_with_matching_pin(self):
        for channels, rate, frames in ((1, 48000, 32), (2, 44100, 32), (2, 48000, 0)):
            with wave.open(str(self.fixture), "wb") as audio:
                audio.setparams((channels, 2, rate, 0, "NONE", ""))
                audio.writeframes(bytes(frames * channels * 2))
            result = MODULE.validate_fixture(self.fixture, hashlib.sha256(self.fixture.read_bytes()).hexdigest())
            self.assertTrue(result["readable"])
            self.assertFalse(result["valid_pinned_stereo_48k"])

    def test_output_parent_cannot_be_redirected_during_inventory(self):
        receipts = self.root / "receipts"
        receipts.mkdir()
        before = MODULE.sha256(self.plugin)

        def redirect(*args):
            receipts.rename(self.root / "old")
            receipts.symlink_to(self.plugin / "Contents", target_is_directory=True)
            return "Test authority"

        with mock.patch.object(MODULE, "codesign_identity", side_effect=redirect), \
                contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            self.invoke(receipts / "receipt.json")
        self.assertEqual(MODULE.sha256(self.plugin), before)
        self.assertFalse((self.root / "old" / "receipt.json").exists())

    def test_plugin_replacement_during_inventory_is_rejected(self):
        output = self.root / "receipt.json"
        binary = self.plugin / "Contents/binary"
        before = MODULE.sha256(self.plugin)

        def replace(*args):
            binary.write_bytes(b"replacement plugin bytes")
            return "Test authority"

        with mock.patch.object(MODULE, "codesign_identity", side_effect=replace), \
                contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            self.invoke(output)
        self.assertNotEqual(MODULE.sha256(self.plugin), before)
        self.assertFalse(output.exists())

    def test_plugin_manifest_digest_is_bound_before_private_staging(self):
        output = self.root / "receipt.json"
        binary = self.plugin / "Contents/binary"
        calls = 0
        real_sha256 = MODULE.sha256

        def digest(path, **kwargs):
            nonlocal calls
            if path == self.plugin:
                calls += 1
                if calls == 1:
                    return "a" * 64
                if calls == 2:
                    return "b" * 64
            return real_sha256(path, **kwargs)

        def mutate(*args):
            binary.write_bytes(b"changed plugin bytes")
            return "Test authority"

        with mock.patch.object(MODULE, "sha256", side_effect=digest), \
                mock.patch.object(MODULE, "codesign_identity", side_effect=mutate), \
                mock.patch.object(MODULE.tempfile, "mkdtemp",
                                  side_effect=AssertionError("private staging started")), \
                contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            self.invoke(output)
        self.assertFalse(output.exists())
        self.assertEqual(calls, 2)

    def test_fixture_change_before_staging_is_rejected(self):
        output = self.root / "receipt.json"

        def mutate(*args):
            self.fixture.write_bytes(b"changed fixture bytes")
            return "Test authority"

        with mock.patch.object(MODULE, "codesign_identity", side_effect=mutate), \
                mock.patch.object(MODULE.tempfile, "mkdtemp",
                                  side_effect=AssertionError("private staging started")), \
                contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            self.invoke(output)
        self.assertFalse(output.exists())

    def test_input_alias_switch_after_precheck_is_rejected_without_deleting(self):
        first = self.root / "first"
        first.mkdir()
        current = self.root / "current"
        current.symlink_to(first, target_is_directory=True)
        receipts = self.root / "receipts"
        receipts.mkdir()
        sentinel = receipts / "keep.txt"
        sentinel.write_text("preserve me")
        output = receipts / "receipt.json"
        publish = MODULE.publish_new

        def switch_alias(source, destination_parent, destination_name):
            current.unlink()
            current.symlink_to(receipts, target_is_directory=True)
            return publish(source, destination_parent, destination_name)

        with mock.patch.object(MODULE, "publish_new", side_effect=switch_alias), \
                contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            self.invoke(output, logic=current / "Logic Pro.app")
        self.assertEqual(sentinel.read_text(), "preserve me")
        self.assertTrue(output.exists())

    def test_existing_input_parent_alias_cannot_change_during_inventory(self):
        current = self.root / "current"
        second = self.root / "second"
        for parent in (current, second):
            bundle = parent / "TONE3000.vst3"
            (bundle / "Contents").mkdir(parents=True)
            (bundle / "Contents" / "binary").write_bytes(b"exact plugin bytes")
        output = second / "TONE3000.vst3" / "receipt.json"

        def redirect(*args):
            current.rename(self.root / "old-current")
            current.symlink_to(second, target_is_directory=True)
            return "Test authority"

        with mock.patch.object(MODULE, "codesign_identity", side_effect=redirect), \
                contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            self.invoke(output, plugin=current / "TONE3000.vst3")
        self.assertFalse(output.exists())

    def test_missing_input_parent_alias_key_cannot_change_during_inventory(self):
        first = self.root / "first"
        second = self.root / "second"
        first.mkdir()
        second.mkdir()
        current = self.root / "current"
        current.symlink_to(first, target_is_directory=True)
        output = self.root / "receipt.json"
        missing_host = current / "Missing Host.app"

        def redirect(*args):
            current.unlink()
            current.symlink_to(second, target_is_directory=True)
            return "Test authority"

        with mock.patch.object(MODULE, "codesign_identity", side_effect=redirect), \
                contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            self.invoke(output, logic=missing_host)
        self.assertFalse(output.exists())

    def test_replacing_output_ancestor_with_real_directory_is_rejected(self):
        parent = self.root / "parent"
        (parent / "receipts").mkdir(parents=True)

        def replace(*args):
            parent.rename(self.root / "old")
            (parent / "receipts").mkdir(parents=True)
            return "Test authority"

        with mock.patch.object(MODULE, "codesign_identity", side_effect=replace), \
                contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            self.invoke(parent / "receipts" / "receipt.json")
        for name in ("parent", "old"):
            self.assertFalse((self.root / name / "receipts" / "receipt.json").exists())

    def test_existing_parent_alias_cannot_receive_a_manifest(self):
        alias = self.root / "alias"
        alias.symlink_to(self.root, target_is_directory=True)
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            self.invoke(alias / "receipts" / "test.json")
        self.assertFalse((self.root / "receipts").exists())

    def test_existing_direct_parent_traversal_preserves_path_semantics(self):
        direct = self.root / "direct"
        direct.mkdir()
        output = direct / ".." / "receipt.json"
        self.assertEqual(self.invoke(output)["status"], "prepared_only")
        nested = direct / "../new/sub/receipt.json"
        self.assertEqual(self.invoke(nested)["status"], "prepared_only")
        self.assertEqual(nested.stat().st_mode & 0o777, 0o600)
        for folder in (nested.parent, nested.parent.parent):
            self.assertEqual(folder.stat().st_mode & 0o777, 0o700)
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            self.invoke(self.root / "missing/../other.json")
        self.assertFalse((self.root / "missing").exists())
        alias = self.root / "alias"
        alias.symlink_to(direct, target_is_directory=True)
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            self.invoke(alias / ".." / "other.json")
        self.assertFalse((self.root / "other.json").exists())

    def test_output_parent_created_by_publication_does_not_change_missing_input(self):
        output = self.root / "new/receipt.json"
        missing_host = self.root / "new/Logic Pro.app"
        result = self.invoke(output, logic=missing_host)
        self.assertEqual(result["status"], "prepared_only")
        self.assertFalse(missing_host.exists())
        self.assertTrue(output.exists())

    def test_nested_output_shares_created_ancestors_with_missing_inputs(self):
        output = self.root / "new/sub/deeper/receipt.json"
        self.fixture = self.root / "new/sub/missing.wav"
        result = self.invoke(output, logic=output.parent / "Logic.app")
        self.assertEqual(result["status"], "prepared_only")
        self.assertFalse(result["hosts"]["logic"]["present"])
        self.assertFalse(result["fixture"]["present"])
        self.assertFalse(self.fixture.exists())

    def test_replaced_nested_shared_parent_is_rejected(self):
        publish = MODULE.publish_new

        def replace(*args):
            publish(*args)
            original = parent.rename(parent.with_name("original"))
            parent.mkdir()
            child = output.relative_to(parent).parts[0]
            (original / child).rename(parent / child)

        for level in (0, 1):
            output = self.root / f"new-{level}/sub/receipt.json"
            parent = output.parents[level]
            with self.subTest(level=level), mock.patch.object(MODULE, "publish_new", side_effect=replace), \
                    contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                self.invoke(output, logic=output.parent / "Logic.app")
            self.assertTrue(output.exists())

    def test_output_parent_moved_inside_bundle_at_exclusive_open(self):
        receipts = self.root / "receipts"
        receipts.mkdir()
        moved = self.plugin / "Contents/receipts"
        real_open = os.open
        writes_inside_plugin = []

        def move_at_open(name, flags, *args, **kwargs):
            if flags & os.O_EXCL and os.path.basename(name) == "receipt.json":
                receipts.rename(moved)
            fd = real_open(name, flags, *args, **kwargs)
            if (moved / "receipt.json").exists():
                writes_inside_plugin.append(name)
            return fd

        with mock.patch.object(os, "open", side_effect=move_at_open), \
                contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            self.invoke(receipts / "receipt.json")
        self.assertTrue(moved.is_dir())
        self.assertEqual(writes_inside_plugin, [])
        self.assertFalse((moved / "receipt.json").exists())

    def test_parent_moved_inside_bundle_at_mkdir(self):
        receipts = self.root / "receipts"
        receipts.mkdir()
        moved = self.plugin / "Contents/receipts"
        real_mkdir = os.mkdir

        def move_at_mkdir(name, *args, **kwargs):
            if os.path.basename(name) == "new":
                receipts.rename(moved)
            real_mkdir(name, *args, **kwargs)
            self.assertFalse((moved / "new").exists())

        with mock.patch.object(os, "mkdir", side_effect=move_at_mkdir), \
                contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            self.invoke(receipts / "new/receipt.json")
        self.assertTrue(moved.is_dir())
        self.assertEqual(list(moved.iterdir()), [])

    def test_missing_host_aliases_cannot_receive_output(self):
        cases = (("Logic Pro.app", "logic pro.app/receipt.json"),
                 ("Lógic.app", "Lo\u0301gic.app/new/receipt.json"),
                 ("Hósts/Logic.app", "ho\u0301sts/LOGIC.APP"))
        for host, output in cases:
            with self.subTest(output=output), contextlib.redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit):
                    self.invoke(self.root / output, self.root / host)
                self.assertFalse((self.root / Path(output).parts[0]).exists())

    def test_output_cannot_occupy_missing_input_ancestor(self):
        self.fixture = self.root / "inputs/fixture.wav"
        host = self.root / "new/Hósts/Logic.app"
        for leaf in ("inputs", "INPUTS", "new", "new/Ho\u0301sts"):
            with self.subTest(leaf=leaf), contextlib.redirect_stderr(io.StringIO()) as error, \
                    self.assertRaises(SystemExit):
                self.invoke(self.root / leaf, logic=host)
            self.assertFalse(os.path.lexists(self.root / Path(leaf).parts[0]))
            self.assertIn("--output must not change an input", error.getvalue())

    def test_unavailable_inputs_below_regular_file_allow_independent_output(self):
        regular = self.fixture
        self.fixture = regular / "missing.wav"
        result = self.invoke(self.root / "receipt.json", logic=regular / "Logic.app")
        self.assertFalse(result["hosts"]["logic"]["present"])
        self.assertFalse(result["fixture"]["present"])
        self.assertEqual(self.fixture_sha256, MODULE.sha256(regular))

    def test_missing_traversal_does_not_change_host_availability(self):
        (self.root / "Logic.app").mkdir()
        host = self.root / "new/../Logic.app"
        for leaf in ("new/receipt.json", "new"):
            with self.subTest(leaf=leaf), contextlib.redirect_stderr(io.StringIO()), \
                    self.assertRaises(SystemExit):
                self.invoke(self.root / leaf, logic=host)
            self.assertFalse(os.path.lexists(self.root / "new"))

    def test_missing_target_of_host_link_is_rejected_before_staging(self):
        host = self.root / "alias"
        host.symlink_to(self.root / "new/Logic.app", target_is_directory=True)
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            self.invoke(self.root / "new/receipt.json", logic=host)
        self.assertFalse(os.path.lexists(self.root / "new"))

    def test_plugin_file_substitution_before_identity_capture_is_rejected(self):
        original = MODULE.check_output
        output = self.root / "receipt.json"

        def swap(*args):
            self.plugin.rename(self.root / "original")
            self.plugin.write_bytes(b"plain file")
            return original(*args)

        with mock.patch.object(MODULE, "check_output", side_effect=swap), \
                contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            self.invoke(output)
        self.assertFalse(output.exists())

    def test_post_publish_resolution_failure_reports_misplaced_receipt_risk(self):
        output = self.root / "receipt.json"
        real_key = MODULE.path_key

        def fail_after_publish(path):
            if output.exists():
                raise RuntimeError("Symlink loop")
            return real_key(path)

        with mock.patch.object(MODULE, "path_key", side_effect=fail_after_publish), \
                contextlib.redirect_stderr(io.StringIO()) as error, self.assertRaises(SystemExit):
            self.invoke(output)
        self.assertIn("check the plug-in bundle", error.getvalue())
        self.assertTrue(output.is_file())

    @unittest.skipUnless(sys.platform == "darwin", "macOS volume aliases")
    def test_missing_host_below_same_directory_with_different_paths(self):
        with tempfile.TemporaryDirectory(dir="/tmp") as folder:
            root = Path(folder)
            host = root.resolve() / "Logic.app"
            with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                self.invoke(root / "LOGIC.app/receipt.json", host)
            self.assertFalse(host.exists())
            data = Path("/System/Volumes/Data") / root.resolve().relative_to("/")
            if data.is_dir() and data.samefile(root):
                with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                    self.invoke(root / "logic.app/receipt.json", data / host.name)
                self.assertFalse(host.exists())
            self.assertEqual(self.invoke(root / "new/receipt.json")["status"], "prepared_only")

    def test_move_during_write_preserves_replacements_even_at_unlink(self):
        for when in ("never", "during_write", "at_unlink"):
            receipts = self.root / f"receipts-{when}"
            receipts.mkdir()
            moved = self.plugin / "Contents" / when
            leaf = moved / "receipt.json"
            replacement = self.root / "replacement"
            replacement.write_text("preserve me")
            publish = MODULE.publish_new

            def move_before_publish(source, destination_parent, destination_name):
                if when != "never":
                    receipts.rename(moved)
                    replacement.replace(leaf)
                return publish(source, destination_parent, destination_name)

            with self.subTest(when=when), mock.patch.object(MODULE, "publish_new", side_effect=move_before_publish):
                if when == "never":
                    self.assertEqual(self.invoke(receipts / leaf.name)["status"], "prepared_only")
                    self.assertFalse(leaf.exists())
                else:
                    with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                        self.invoke(receipts / leaf.name)
                    self.assertTrue(leaf.exists(), "cleanup deleted the replacement")
                    self.assertEqual(leaf.read_text(), "preserve me")

    def test_publish_cannot_replace_a_racing_file_or_directory(self):
        publish = MODULE.publish_new

        def collide(source, destination_parent, destination_name):
            destination = self.root / destination_name
            if stat.S_ISDIR(os.stat(destination_name, dir_fd=source).st_mode):
                destination.mkdir()
            else:
                destination.write_text("preserve me")
            publish(source, destination_parent, destination_name)

        for name in ("receipt.json", "new/sub/receipt.json"):
            with self.subTest(name=name), mock.patch.object(MODULE, "publish_new", side_effect=collide), \
                    contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as rejected:
                self.invoke(self.root / name)
            self.assertEqual(rejected.exception.code, 2)
        self.assertEqual((self.root / "receipt.json").read_text(), "preserve me")
        self.assertEqual(list((self.root / "new").iterdir()), [])

    @unittest.skipUnless(sys.platform == "darwin", "requires RENAME_NOFOLLOW_ANY")
    def test_symlink_swap_at_publish_cannot_redirect_a_subtree(self):
        receipts = self.root / "receipts"
        receipts.mkdir()
        moved = self.plugin / "Contents/receipts"
        publish = MODULE.publish_new

        def redirect(source, destination_parent, destination_name):
            receipts.rename(moved)
            receipts.symlink_to(moved, target_is_directory=True)
            publish(source, destination_parent, destination_name)

        with mock.patch.object(MODULE, "publish_new", side_effect=redirect), \
                contextlib.redirect_stderr(io.StringIO()) as error, self.assertRaises(SystemExit):
            self.invoke(receipts / "new/sub/receipt.json")
        self.assertIn("check the plug-in bundle", error.getvalue())
        self.assertEqual(json.loads((moved / "new/sub/receipt.json").read_text())["status"],
                         "prepared_only")

    def test_replacement_after_publish_is_detected_and_preserved(self):
        output = self.root / "receipt.json"
        publish = MODULE.publish_new

        def replace(source, destination_parent, destination_name):
            publish(source, destination_parent, destination_name)
            fd = os.open(destination_name, os.O_WRONLY | os.O_TRUNC, dir_fd=destination_parent)
            try:
                os.write(fd, b"preserve me")
            finally:
                os.close(fd)

        with mock.patch.object(MODULE, "publish_new", side_effect=replace), \
                contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            self.invoke(output)
        self.assertEqual(output.read_text(), "preserve me")

    def test_cleanup_never_removes_a_replacement_staging_directory(self):
        publish = MODULE.publish_new
        for fail in (False, True):
            with self.subTest(post_publish_error=fail):
                stage = self.root.resolve() / f"stage-{fail}"
                stage.mkdir()
                replacement = self.root / f"other-{fail}"
                replacement.mkdir()
                (replacement / "keep.txt").write_text("unrelated data")
                output = self.root / f"receipt-{fail}.json"

                def swap(*args):
                    publish(*args)
                    scratch, = stage.iterdir()
                    replacement.replace(scratch)
                    if fail:
                        raise ValueError("injected post-publication failure")

                with mock.patch.object(MODULE, "STAGING_ROOT", stage), \
                        mock.patch.object(MODULE, "publish_new", side_effect=swap):
                    if fail:
                        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                            self.invoke(output)
                    else:
                        self.invoke(output)
                self.assertTrue(output.is_file())
                self.assertEqual([p.read_text() for p in stage.glob("*/keep.txt")], ["unrelated data"])

    def test_fixture_change_after_publish_is_detected(self):
        output = self.root / "receipt.json"
        publish = MODULE.publish_new

        def replace(source, destination_parent, destination_name):
            publish(source, destination_parent, destination_name)
            self.fixture.write_bytes(b"preserve fixture bytes")

        with mock.patch.object(MODULE, "publish_new", side_effect=replace), \
                contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            self.invoke(output)
        self.assertTrue(output.exists())

    def test_parent_move_during_final_input_hashes_never_reports_success(self):
        digest = MODULE.fixture_fingerprint
        for phase in ("after", "before"):
            parent = self.root / phase
            parent.mkdir()
            moved = self.root / f"{phase}-moved"
            output = parent / "receipt.json"
            calls = 0

            def move_at_digest(path):
                nonlocal calls
                calls += 1
                # Baseline, initial checks, pre-rename, post-rename.
                if calls == (3 if phase == "before" else 4):
                    parent.rename(moved)
                    parent.mkdir()
                return digest(path)

            with self.subTest(phase=phase), \
                    mock.patch.object(MODULE, "fixture_fingerprint", side_effect=move_at_digest), \
                    contextlib.redirect_stderr(io.StringIO()) as error, self.assertRaises(SystemExit):
                self.invoke(output)
            self.assertIn("check the plug-in bundle", error.getvalue())
            self.assertFalse(output.exists())
            self.assertEqual((moved / output.name).exists(), phase == "after")

    def test_move_of_any_new_parent_during_readback_is_detected(self):
        pread = os.pread
        for level in (0, 1):
            output = self.root / f"new-{level}/sub/receipt.json"
            parent = output.parents[level]
            moved = self.root / f"moved-{level}"

            def move_during_read(*args):
                data = pread(*args)
                parent.rename(moved)
                parent.mkdir()
                return data

            with self.subTest(level=level), mock.patch.object(os, "pread", side_effect=move_during_read), \
                    contextlib.redirect_stderr(io.StringIO()) as error, self.assertRaises(SystemExit):
                self.invoke(output)
            self.assertIn("check the plug-in bundle", error.getvalue())
            self.assertFalse(output.exists())
            self.assertTrue((moved / output.relative_to(parent)).is_file())

    def test_identical_bytes_in_a_replacement_inode_do_not_pass_readback(self):
        output = self.root / "receipt.json"
        publish = MODULE.publish_new

        def replace(*args):
            publish(*args)
            contents = output.read_bytes()
            output.rename(self.root / "original")
            output.write_bytes(contents)

        with mock.patch.object(MODULE, "publish_new", side_effect=replace), \
                contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            self.invoke(output)
        self.assertEqual(output.read_bytes(), (self.root / "original").read_bytes())

    def test_cross_volume_publish_leaves_leaf_and_missing_subtree_untouched(self):
        stage = self.root.resolve() / "staging"
        stage.mkdir()
        for leaf in ("receipt.json", "new/sub/receipt.json"):
            with self.subTest(leaf=leaf), mock.patch.object(MODULE, "STAGING_ROOT", stage), \
                    contextlib.redirect_stderr(io.StringIO()) as error, \
                    mock.patch.object(MODULE, "publish_new",
                                      side_effect=OSError(errno.EXDEV, os.strerror(errno.EXDEV))) as move, \
                    self.assertRaises(SystemExit) as rejected:
                self.invoke(self.root / leaf)
            move.assert_called_once()
            self.assertEqual(move.call_args.args[2], Path(leaf).parts[0])
            self.assertEqual(rejected.exception.code, 2)
            self.assertIn(os.strerror(errno.EXDEV), error.getvalue())
            self.assertFalse(os.path.lexists(self.root / Path(leaf).parts[0]))
            self.assertEqual(list(stage.iterdir()), [])

    def test_output_cannot_change_inputs(self):
        hardlink = self.root / "hard"
        os.link(self.fixture, hardlink)
        alias = self.root / "alias"
        alias.symlink_to(self.plugin)
        escape = self.plugin / "escape"
        escape.symlink_to(self.root)
        before = MODULE.sha256(self.plugin)
        for path in (self.fixture, hardlink, self.plugin, self.plugin / "new/receipt",
                     self.plugin / "Contents/binary", alias / "new", escape / "new"):
            with self.subTest(path=path), contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                self.invoke(path)
        self.assertEqual(before, MODULE.sha256(self.plugin))
        self.assertEqual(self.fixture_sha256, hashlib.sha256(self.fixture.read_bytes()).hexdigest())

    def test_output_help_documents_same_volume_limit(self):
        with mock.patch.dict(os.environ, {"COLUMNS": "32"}), \
                contextlib.redirect_stdout(io.StringIO()) as help_text, \
                mock.patch.object(sys, "argv", [str(MODULE_PATH), "--help"]), \
                self.assertRaises(SystemExit) as exited:
            MODULE.main()
        self.assertEqual(exited.exception.code, 0)
        normalized = re.sub(r"\s+", " ", help_text.getvalue())
        self.assertIn("same volume as fixed staging", normalized)
        self.assertIn("Cross-volume output is", normalized)
        self.assertIn("rejected", normalized)


if __name__ == "__main__":
    unittest.main()
