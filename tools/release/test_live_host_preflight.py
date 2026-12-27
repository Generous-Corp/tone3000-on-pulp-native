"""Focused tests for the fail-closed live-host preflight planner."""
from copy import deepcopy
from pathlib import Path
from types import SimpleNamespace
import importlib.util
import json
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "tools/release/live_host_preflight.py"
SPEC = importlib.util.spec_from_file_location("live_host_preflight", SCRIPT)
preflight = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(preflight)


class LiveHostPreflight(unittest.TestCase):
    def setUp(self):
        self.args = SimpleNamespace(
            plugin=Path("/release/TONE3000.vst3"), fixture=Path("/release/input.wav"),
            source_commit="a" * 40, pulp_version="1.319.0", pulp_source_commit="b" * 40,
            pulp_sdk_archive_sha256="c" * 64, vellum_version="0.2.13",
            vellum_archive_sha256="d" * 64, logic_path=Path("/Applications/Logic Pro.app"),
            reaper_path=Path("/Applications/REAPER.app"), pro_tools_path=Path("/Applications/Pro Tools.app"),
            output=None,
        )
        self.manifest = {
            "plugin": {"path": str(self.args.plugin), "exists": True, "format": "VST3", "sha256": "1" * 64},
            "fixture": {"path": str(self.args.fixture), "sha256": "2" * 64,
                        "valid_pinned_stereo_48k": True},
            "hosts": {
                host: {"present": True, "path": str(path), "bundle_id": f"com.example.{host}",
                       "version": "1.0", "build": "10"}
                for host, path in (("logic", self.args.logic_path), ("reaper", self.args.reaper_path),
                                   ("pro_tools", self.args.pro_tools_path))
            },
            "provenance": {"codesign_identity": "Developer ID Application: TONE3000 (AAAAAAAAAA)"},
            "matrix": {"sample_rates_hz": [44100, 48000, 96000], "block_sizes": [32, 64, 128],
                       "instances": [1, 4]},
        }
        self.patches = (
            mock.patch.object(preflight, "_fingerprints", return_value=("VST3", {
                "--plugin": (self.args.plugin, (), "1" * 64),
                "--fixture": (self.args.fixture, (), "2" * 64),
            })),
            mock.patch.object(preflight.prepare, "inventory", return_value=self.manifest),
        )
        for patch in self.patches:
            patch.start()
            self.addCleanup(patch.stop)

    def test_ready_report_is_inventory_only_and_all_manual_results_pending(self):
        report = preflight.build_preflight(self.args, now="2026-12-27T22:00:00Z")
        self.assertEqual(report["status"], "ready_for_manual_observation")
        self.assertEqual(report["claims"], {"live_host_verification": False, "realtime_a2": False})
        self.assertTrue(report["manual_observations_required"])
        self.assertEqual(report["required_formats"], list(preflight.FORMATS))
        self.assertTrue(report["manual_checklist_15_minutes"])
        self.assertTrue(all(item["result"] == "pending" for item in report["manual_checklist_15_minutes"]))

    def test_missing_host_fails_closed_without_claim(self):
        manifest = deepcopy(self.manifest)
        manifest["hosts"]["reaper"]["present"] = False
        with mock.patch.object(preflight.prepare, "inventory", return_value=manifest):
            report = preflight.build_preflight(self.args)
        self.assertEqual(report["status"], "blocked")
        self.assertTrue(any("reaper" in blocker for blocker in report["blockers"]))
        self.assertFalse(report["claims"]["live_host_verification"])

    def test_missing_signature_and_fixture_fail_closed(self):
        manifest = deepcopy(self.manifest)
        manifest["provenance"]["codesign_identity"] = None
        manifest["fixture"]["valid_pinned_stereo_48k"] = False
        with mock.patch.object(preflight.prepare, "inventory", return_value=manifest):
            report = preflight.build_preflight(self.args)
        self.assertEqual(report["status"], "blocked")
        self.assertEqual(len(report["blockers"]), 2)

    def test_output_must_be_new_file(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "preflight.json"
            report = {"schema": "tone3000.live-host-preflight.v1"}
            preflight.write_output(path, report)
            self.assertEqual(json.loads(path.read_text()), report)
            with self.assertRaises(ValueError):
                preflight.write_output(path, report)


if __name__ == "__main__":
    unittest.main()
