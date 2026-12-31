"""Synthetic inventory checks only. No live host or real signing evidence."""
from contextlib import redirect_stderr, redirect_stdout
from copy import deepcopy
import io
import json
from pathlib import Path
import plistlib
import struct
import subprocess
import unittest
from unittest import mock

import live_host_preflight as preflight
import test_verify_live_host_receipt as samples


class LiveHostPreflight(unittest.TestCase):
    def setUp(self):
        # Share the receipt verifier's temporary bundle layouts and inventory producer.
        self.sample = samples.LiveReceipt()
        self.addCleanup(self.sample.doCleanups)
        self.sample.setUp()
        self.manifest_path = self.sample.root / "inventory.json"
        self.commands = []
        patch = mock.patch.object(subprocess, "run", side_effect=self.apple_command)
        patch.start()
        self.addCleanup(patch.stop)
        self.select("VST3")

    def apple_command(self, command, **options):
        self.commands.append(command)
        self.assertTrue(options["check"])
        self.assertGreater(options["timeout"], 0)
        if command[0] == "/usr/bin/plutil":
            info = plistlib.loads(options["input"])
            return subprocess.CompletedProcess(command, 0, stdout=plistlib.dumps(info, fmt=plistlib.FMT_BINARY))
        self.assertEqual(command[0], "/usr/bin/codesign")
        return subprocess.CompletedProcess(command, 0, stderr="Authority=Developer ID Application: Synthetic (AAAAAAAAAA)\n")

    def select(self, fmt):
        self.manifest = self.sample.manifest if fmt == "VST3" else self.sample.inventory(fmt)
        self.bundle = Path(self.manifest["plugin"]["path"])
        self.module = self.bundle / "Contents/MacOS" / preflight.installer.NAME
        kind = 2 if fmt == "Standalone" else 8
        self.module.write_bytes(struct.pack("<10I", 0xfeedfacf, 0x0100000c, 0, kind, 1, 8, 0, 0, 1, 8))
        self.payload = preflight.gate.bundle_sha256(self.bundle)
        self.manifest["plugin"]["sha256"] = self.payload
        if fmt == "AAX":
            self.sample.approval["pace_verified_aax_sha256"] = self.payload
        self.sample.approval["bundle_sha256_by_format"][fmt] = self.payload
        self.sample.pin = samples.save(self.sample.approval_path, self.sample.approval)

    def run_preflight(self, *, blocked=False, manifest=None, **override):
        pin = samples.save(self.manifest_path, self.manifest if manifest is None else manifest)
        args = dict(installer_receipt=self.sample.approval_path, installer_receipt_sha256=self.sample.pin,
                    manifest=self.manifest_path, manifest_sha256=pin, payload_bundle_sha256=self.payload)
        args.update(override)
        options = [arg for key, value in args.items() for arg in ("--" + key.replace("_", "-"), str(value))]
        out = io.StringIO()
        with redirect_stdout(out):
            code = preflight.main(options)
        result = json.loads(out.getvalue())
        self.assertEqual(code, 2 if blocked else 0, result)
        self.assertEqual(result["status"], "blocked" if blocked else "ready_for_manual_observation")
        self.assertEqual(result["claims"], {"live_host_verification": False, "realtime_a2": False})
        self.assertTrue(result["manual_observations_required"])
        self.assertNotIn("receipt_timestamp_utc", result)
        self.assertNotIn("loaded_module_identity", result)
        if blocked:
            self.assertTrue(result["reason"])
            self.assertNotIn("cells", result)
        return result

    def prepare_v005(self):
        self.sample.select_successor()
        self.select("VST3")
        plist = self.bundle / "Contents/Info.plist"
        info = plistlib.loads(plist.read_bytes())
        info.update(CFBundleVersion="0.0.5", CFBundleShortVersionString="0.0.5")
        plist.write_bytes(plistlib.dumps(info))
        build = self.bundle / "Contents/Resources/pulp-build-info.json"
        record = json.loads(build.read_bytes())
        record["product"]["version"] = "0.0.5"
        samples.save(build, record)
        self.select("VST3")

    def test_five_format_inventory_only_and_all_cells_pending(self):
        cells = set()
        for fmt, host in preflight.gate.HOSTS.items():
            with self.subTest(fmt=fmt):
                self.select(fmt)
                report = self.run_preflight()
                self.assertEqual(report["host"], host)
                self.assertEqual(report["installed_module"]["sha256"], samples.digest(self.module))
                self.assertEqual(report["installed_module"]["inode"], self.module.stat().st_ino)
                self.assertEqual(report["installed_module"]["device"], self.module.stat().st_dev)
                self.assertEqual(report["required_collection_size"], 90)
                fields = set(report["required_receipt_fields"])
                self.assertLessEqual({"signin_record_sha256", "tier_observations"}, fields)
                self.assertFalse(fields & {"catalog_auth_persisted", "explicit_logout", "impulse_latency_frames"})
                self.assertEqual(len(report["cells"]), 18)
                self.assertTrue(all(row["result"] == "pending" for row in report["manual_checklist"]))
                for row in report["cells"]:
                    self.assertEqual(row["result"], "pending")
                    cells.add((fmt, row["sample_rate"], row["block_size"], row["instance_count"]))
        self.assertEqual(cells, preflight.gate.CELLS)
        self.assertEqual(len(cells), 90)

    def test_rehash_cannot_hide_missing_bundle_artwork(self):
        icon = self.bundle / "Contents/Resources/AppIcon.icns"
        icon.unlink()
        self.select("VST3")
        self.assertIn("expected the bundle icon", self.run_preflight(blocked=True)["reason"])

    def test_v005_compares_receipt_plist_and_build_record_even_when_rehashed(self):
        opts = {"release_version": "0.0.5"}
        self.assertIn("expected installer receipt", self.run_preflight(blocked=True, **opts)["reason"])
        self.sample.select_successor()
        self.sample.approval["a2_execution"] = "cpu"
        self.select("VST3")
        self.assertIn("requires A2 GPU", self.run_preflight(blocked=True, **opts)["reason"])
        del self.sample.approval["a2_execution"]
        self.select("VST3")
        self.assertIn("expected installer receipt", self.run_preflight(blocked=True)["reason"])
        self.assertIn("wrong bundle identity", self.run_preflight(blocked=True, **opts)["reason"])
        plist = self.bundle / "Contents/Info.plist"
        info = plistlib.loads(plist.read_bytes())
        info.update(CFBundleVersion="0.0.5", CFBundleShortVersionString="0.0.5")
        plist.write_bytes(plistlib.dumps(info))
        self.select("VST3")
        self.assertIn("mismatched product provenance", self.run_preflight(blocked=True, **opts)["reason"])
        build = self.bundle / "Contents/Resources/pulp-build-info.json"
        record = json.loads(build.read_bytes())
        record["product"]["version"] = "0.0.5"
        samples.save(build, record)
        self.select("VST3")
        report = self.run_preflight(**opts)
        self.assertEqual(report["required_collection_size"], 90)
        self.assertEqual(len(report["cells"]), 18)
        self.assertIn("expected installer receipt", self.run_preflight(blocked=True)["reason"])

    def test_v005_explains_baseline_and_both_capture_collections(self):
        self.prepare_v005()
        report = self.run_preflight(release_version="0.0.5")
        self.assertEqual([row["name"] for row in report["required_collections"]],
                         ["baseline", "A2Lite", "A2Full"])
        self.assertEqual([row["cell_count"] for row in report["required_collections"]], [90, 90, 90])
        self.assertFalse(report["required_collections"][0]["capture_required"])
        self.assertTrue(all(row["capture_required"] for row in report["required_collections"][1:]))
        self.assertEqual([row["requested"] for row in report["required_collections"]], [True, False, False])
        cell = self.sample.add_tiers(self.sample.observation(self.manifest, 48000, 128, 1))
        self.assertEqual(set(report["required_receipt_fields"]), set(cell))
        self.assertEqual(set(report["allowed_receipt_fields"]), set(cell) | {"render_source"})
        self.assertNotIn("a2_capture", report["required_collection_entry_fields"])
        self.assertNotIn("a2_tier", report["allowed_receipt_fields"])

    def test_a2_tier_preflight_reports_pending_capture_and_pinned_model(self):
        self.prepare_v005()
        report = self.run_preflight(release_version="0.0.5", a2_tier="A2Lite")
        self.assertEqual(report["a2_tier"], "A2Lite")
        self.assertEqual(report["a2_capture"], {"required": True, "status": "pending"})
        self.assertEqual(report["a2_model_identity"], {
            "tier": "A2Lite", "model_id": preflight.gate.A2_MODEL_IDS["A2Lite"],
            "model_sha256": preflight.gate.A2_MODEL_SHA256,
            "status": "expected_pinned_identity",
        })
        self.assertIn("a2_capture", report["required_collection_entry_fields"])
        self.assertIn("a2_capture_sha256", report["required_collection_entry_fields"])
        self.assertIn("a2_nam", report["required_receipt_fields"])
        self.assertIn("a2_model_id", report["required_receipt_fields"])
        self.assertNotIn("tier_observations", report["required_receipt_fields"])
        self.assertNotIn("a2_tier", report["allowed_receipt_fields"])
        self.assertIn("Observe A2Lite on the GPU", report["manual_checklist"][2]["instruction"])

    def test_both_tiers_describe_the_exact_capture_contract(self):
        self.prepare_v005()
        for tier, identity in preflight.gate.A2_MODEL_IDS.items():
            with self.subTest(tier=tier):
                report = self.run_preflight(release_version="0.0.5", a2_tier=tier)
                self.assertEqual(set(report["required_receipt_fields"]), preflight.gate.live_a2_capture.RECEIPT_FIELDS)
                self.assertEqual(report["allowed_receipt_fields"], report["required_receipt_fields"])
                self.assertEqual(report["a2_model_identity"]["model_id"], identity)
                self.assertEqual([r["name"] for r in report["required_collections"] if r["requested"]], [tier])
                self.assertEqual(set(report["required_collection_entry_fields"]), set(preflight.gate.CELL_INPUTS))
                self.assertTrue(all(r["result"] == "pending" for r in report["cells"]))

    def test_a2_tier_is_rejected_for_v004_and_unknown_selector_is_not_accepted(self):
        self.assertIn("requires release version 0.0.5",
                      self.run_preflight(blocked=True, a2_tier="A2Lite")["reason"])
        with redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            self.run_preflight(a2_tier="A2")

    def test_a_cpu_release_lists_its_two_tests_per_format(self):
        self.sample.approval["a2_execution"] = "cpu"
        self.select("VST3")
        report = self.run_preflight()
        self.assertEqual([(row["sample_rate"], row["block_size"], row["instance_count"], row["a1_gpu_observation"])
                          for row in report["cells"]], [(44100, 32, 4, False), (48000, 128, 1, True)])
        self.assertEqual(report["required_collection_size"], 10)
        self.assertNotIn("rendered_output_sha256", report["required_receipt_fields"])
        self.assertIn("fixture_sha256", report["required_receipt_fields"])
        self.select("Standalone")
        self.assertNotIn("fixture_sha256", self.run_preflight()["required_receipt_fields"])
        del self.sample.approval["a2_execution"]
        self.select("VST3")
        self.assertIn("rendered_output_sha256", self.run_preflight()["required_receipt_fields"])

    def test_the_manual_steps_match_what_each_release_records(self):
        def steps():
            self.sample.pin = samples.save(self.sample.approval_path, self.sample.approval)
            return [row["instruction"] for row in self.run_preflight()["manual_checklist"]]
        dropped = ("measured latency", "output SHA-256")
        for fmt in preflight.gate.HOSTS:
            with self.subTest(fmt=fmt):
                self.sample.approval.pop("a2_execution", None)
                self.select(fmt)
                self.assertEqual(steps(), list(preflight.CHECKLIST))
                self.assertTrue(all(term in " ".join(preflight.CHECKLIST) for term in dropped))
                self.sample.approval["a2_execution"] = "cpu"
                listed = steps()
                text = " ".join(listed)
                self.assertEqual(len(listed), len(preflight.CHECKLIST))
                self.assertFalse(any(term in text for term in dropped))
                self.assertIn("play the A1 model with GPU on", text)
                self.assertEqual("delay Pro Tools shows" in text, fmt == "AAX")
                self.assertEqual("Play a live input" in text, fmt == "Standalone")
                self.assertEqual("Quit and reopen the app" in text, fmt == "Standalone")
                self.assertEqual("pinned fixture" in text, fmt != "Standalone")

    def test_codesign_required_and_tied_to_approved_leaf_and_team(self):
        self.run_preflight()
        verify = next(command for command in self.commands if "--verify" in command)
        self.assertIn("--strict", verify)
        self.assertIn("--deep", verify)
        self.assertIn('certificate leaf[subject.OU] = "AAAAAAAAAA"', " ".join(verify))
        self.assertIn("certificate leaf[field.1.2.840.113635.100.6.1.13] exists", " ".join(verify))
        self.assertEqual(verify[-1], str(self.bundle))
        for identity in (None, "Apple Development: Synthetic (AAAAAAAAAA)",
                         "Developer ID Application: Synthetic (BBBBBBBBBB)",
                         "Developer ID Application: Changed (AAAAAAAAAA)"):
            with self.subTest(identity=identity):
                self.manifest["provenance"]["codesign_identity"] = identity
                self.run_preflight(blocked=True)

    def test_unsigned_bundle_or_codesign_timeout(self):
        for error in (subprocess.CalledProcessError(1, "codesign"), subprocess.TimeoutExpired("codesign", 60)):
            with self.subTest(error=error), mock.patch.object(preflight, "check_signature", side_effect=error):
                self.run_preflight(blocked=True)

    def test_missing_or_changed_host(self):
        for key, value in (("present", False), ("version", ""), ("build", "999"), ("bundle_id", "wrong")):
            with self.subTest(key=key):
                manifest = deepcopy(self.manifest)
                manifest["hosts"]["reaper"][key] = value
                self.run_preflight(blocked=True, manifest=manifest)
        self.select("Standalone")
        self.manifest["hosts"]["standalone"]["path"] = str(self.sample.hosts["logic"])
        self.run_preflight(blocked=True)

    def test_missing_or_replaced_fixture(self):
        self.sample.fixture.write_bytes(b"changed WAV")
        self.run_preflight(blocked=True)
        self.sample.fixture.unlink()
        self.run_preflight(blocked=True)

    def test_pins_matrix_provenance_and_claims(self):
        for key in ("installer_receipt_sha256", "manifest_sha256", "payload_bundle_sha256"):
            with self.subTest(key=key):
                self.run_preflight(blocked=True, **{key: "0" * 64})
        for section, key, invalid in (("matrix", "instances", [1]), ("plugin", "path", "/other.vst3"),
                                      ("provenance", "source_commit", "1" * 40), ("claims", "realtime_a2", True),
                                      ("claims", "live_host_verification", 0), ("fixture", "readable", False)):
            with self.subTest(field=key):
                manifest = deepcopy(self.manifest)
                manifest[section][key] = invalid
                self.run_preflight(blocked=True, manifest=manifest)
        self.manifest["created_utc"] = "2099-12-31T23:59:59Z"
        self.run_preflight(blocked=True)

    def test_preflight_rejects_local_vst3_if_installer_has_different_bytes(self):
        self.sample.approval["bundle_sha256_by_format"]["VST3"] = "8" * 64
        self.sample.pin = samples.save(self.sample.approval_path, self.sample.approval)
        result = self.run_preflight(blocked=True)
        self.assertIn("pinned installer payload", result["reason"])

    def test_pace_digest_and_held_sdk(self):
        self.select("AAX")
        for key, invalid in (("pace_verified_aax_sha256", "2" * 64), ("sdk", "1.315.0")):
            with self.subTest(key=key):
                pin = samples.save(self.sample.approval_path, {**self.sample.approval, key: invalid})
                self.run_preflight(blocked=True, installer_receipt_sha256=pin)

    def test_changed_module_before_or_during_preflight(self):
        original = self.module.read_bytes()
        self.module.write_bytes(original + b"replaced")
        self.run_preflight(blocked=True)
        self.module.write_bytes(original)
        with mock.patch.object(preflight, "check_signature", side_effect=lambda *_: self.module.write_bytes(b"new")):
            result = self.run_preflight(blocked=True)
        self.assertIn("changed during preflight", result["reason"])

    def test_rebound_module_with_identical_bytes(self):
        replacement = self.sample.root / "replacement"
        replacement.write_bytes(self.module.read_bytes())
        replacement.chmod(0o755)
        with mock.patch.object(preflight, "check_signature", side_effect=lambda *_: replacement.replace(self.module)):
            result = self.run_preflight(blocked=True)
        self.assertIn("changed during preflight", result["reason"])
        self.assertEqual(preflight.gate.bundle_sha256(self.bundle), self.payload)

    def test_dirty_build_record_even_with_matching_payload(self):
        path = self.bundle / "Contents/Resources/pulp-build-info.json"
        record = json.loads(path.read_bytes())
        record["product"]["source_git_dirty"] = True
        samples.save(path, record)
        self.payload = self.manifest["plugin"]["sha256"] = preflight.gate.bundle_sha256(self.bundle)
        self.sample.approval["bundle_sha256_by_format"]["VST3"] = self.payload
        self.sample.pin = samples.save(self.sample.approval_path, self.sample.approval)
        self.assertIn("dirty", self.run_preflight(blocked=True)["reason"])


if __name__ == "__main__":
    unittest.main()
