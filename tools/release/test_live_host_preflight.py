"""Synthetic inventory checks only. No live host or real signing evidence."""
from contextlib import redirect_stderr, redirect_stdout
from copy import deepcopy
import io
import json
from pathlib import Path
import plistlib
import shlex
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
        # The verifier's historical generic v0.0.4 fixture cannot publish.
        self.sample.approval["a2_execution"] = "cpu"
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
        self.manifest = (self.sample.manifest if fmt == "VST3"
                         else self.sample.inventory(fmt, version=self.sample.approval["version"]))
        self.bundle = Path(self.manifest["plugin"]["path"])
        self.module = self.bundle / "Contents/MacOS" / preflight.installer.NAME
        self.repin(fmt)

    def repin(self, fmt, tail=b""):
        """Rewrite the selected module with a tail, then pin the new bundle bytes everywhere."""
        kind = 2 if fmt == "Standalone" else 8
        self.module.write_bytes(struct.pack("<10I", 0xfeedfacf, 0x0100000c, 0, kind, 1, 8, 0, 0, 1, 8) + tail)
        self.payload = preflight.gate.bundle_sha256(self.bundle)
        self.manifest["plugin"]["sha256"] = self.payload
        if fmt == "AAX":
            self.sample.approval["pace_verified_aax_sha256"] = self.payload
        self.sample.approval["bundle_sha256_by_format"][fmt] = self.payload
        self.sample.pin = samples.save(self.sample.approval_path, self.sample.approval)

    def run_preflight(self, *, blocked=False, blocked_cells=False, manifest=None, **override):
        pin = samples.save(self.manifest_path, self.manifest if manifest is None else manifest)
        args = dict(installer_receipt=self.sample.approval_path, installer_receipt_sha256=self.sample.pin,
                    manifest=self.manifest_path, manifest_sha256=pin, payload_bundle_sha256=self.payload)
        args.update(override)
        options = [arg for key, value in args.items() for arg in ("--" + key.replace("_", "-"), str(value))]
        out = io.StringIO()
        with redirect_stdout(out):
            code = preflight.main(options)
        result = json.loads(out.getvalue())
        blocked = blocked or blocked_cells
        self.assertEqual(code, 2 if blocked else 0, result.get("reason"))
        self.assertEqual(result["status"], "blocked" if blocked else "ready_for_manual_observation")
        self.assertEqual(result["claims"], {"live_host_verification": False, "realtime_a2": False})
        self.assertTrue(result["manual_observations_required"])
        self.assertNotIn("receipt_timestamp_utc", result)
        self.assertNotIn("loaded_module_identity", result)
        if blocked:
            self.assertTrue(result["reason"])
            if not blocked_cells:
                self.assertNotIn("cells", result)
        return result

    def prepare_v005(self):
        del self.sample.approval["a2_execution"]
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

    def test_missing_host_does_not_expose_app_path(self):
        self.run_preflight()
        self.manifest["hosts"]["reaper"]["path"] = str(self.sample.root / "private-canary.app")
        result = self.run_preflight(blocked=True)
        self.assertNotIn("private-canary", json.dumps(result))
        self.assertEqual(result["reason"], "host Info.plist is too large or changed while reading")
        with mock.patch.object(preflight, "check_inputs", side_effect=OSError("private-canary.app")):
            self.assertEqual(self.run_preflight(blocked=True)["reason"], "invalid or unavailable live evidence")

    def test_host_plist_is_bounded_before_preflight_read(self):
        path = Path(self.manifest["hosts"]["reaper"]["path"]) / "Contents/Info.plist"
        with path.open("ab") as stream:
            stream.truncate(65537)
        with mock.patch("os.fdopen", side_effect=AssertionError("read preflight plist")), \
                self.assertRaisesRegex(ValueError, "^host Info.plist is too large or changed while reading$"):
            preflight.check_host(self.manifest, "VST3")

    def test_private_options_never_echo_supplied_values(self):
        import derive_live_fixture
        import verify_v004_publication
        for main, option in ((preflight.main, "--a2-tier"), (preflight.main, "--release-version"),
                             (preflight.gate.main, "--a2-tier"), (preflight.gate.main, "--release-version"),
                             (verify_v004_publication.main, "--phase"),
                             (verify_v004_publication.main, "--release-version"),
                             (verify_v004_publication.main, "--release-id"),
                             (verify_v004_publication.main, "--package-id"),
                             (verify_v004_publication.main, "--checksum-id"),
                             (derive_live_fixture.main, None)):
            argv = ([option] if option else []) + ["private-canary"]
            with self.subTest(cli=main.__module__, option=option), redirect_stderr(io.StringIO()) as err, \
                    mock.patch("sys.argv", ["private-canary-program", *argv]):
                with self.assertRaises(SystemExit) as failure:
                    main(argv)
                self.assertEqual(failure.exception.code, 2)
                self.assertNotIn("private-canary", err.getvalue())
                self.assertIn("invalid evidence arguments", err.getvalue())

    def test_producer_private_cli_diagnostics(self):
        import produce_live_a2_capture as producer
        argv = ["private-canary-program", "--tools-dir", ".", "--out", "result"]
        for role in ("receipt", "observed-cell", "schedule", "source-trace", "audio-map", "raw-lane"):
            argv.extend(["--" + role, role + ".json", "--" + role + "-sha256", "a" * 64])
        argv.append("--private-canary-option")
        with mock.patch("sys.argv", argv), redirect_stderr(io.StringIO()) as err:
            with self.assertRaises(SystemExit) as failure:
                producer.main()
        self.assertEqual(failure.exception.code, 2)
        self.assertNotIn("private-canary", err.getvalue())
        self.assertIn("produce_live_a2_capture.py: error: invalid evidence arguments", err.getvalue())

    def test_v005_baseline_all_five_formats_pending(self):
        self.prepare_v005()
        cells = set()
        for fmt, host in preflight.gate.HOSTS.items():
            with self.subTest(fmt=fmt):
                self.select(fmt)
                report = self.run_preflight(release_version="0.0.5")
                self.assertEqual(report["host"], host)
                self.assertEqual(report["required_collections"][0]["status"], "pending")
                listed = [row["instruction"] for row in report["manual_checklist"]]
                if fmt != "Standalone":
                    self.assertEqual(listed, list(preflight.CHECKLIST))
                steps = " ".join(listed)
                self.assertIn("measured latency", steps)
                self.assertIn("output SHA-256", steps)
                self.assertEqual("one GPU owner" in steps, fmt == "Standalone")
                self.assertIn("rendered_output_sha256", report["required_receipt_fields"])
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

    def test_v005_requires_gpu_evidence_pins_even_for_baseline(self):
        self.prepare_v005()
        for key in ("a2_release_pair", "a2_calibration_receipt_sha256", "a2_timing_manifest_sha256"):
            with self.subTest(missing=key):
                receipt = dict(self.sample.approval)
                del receipt[key]
                self.sample.pin = samples.save(self.sample.approval_path, receipt)
                self.run_preflight(blocked=True, release_version="0.0.5")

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
        self.assertNotIn("a2_replay", report)
        self.assertNotIn("a2_replay_sha256", report["required_collection_entry_fields"])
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
        self.assertIn("a2_replay", report["required_collection_entry_fields"])
        self.assertIn("a2_replay_sha256", report["required_collection_entry_fields"])
        self.assertIn("a2_raw_lane_sha256", report["required_receipt_fields"])
        self.assertIn("a2_replay_sha256", report["required_receipt_fields"])
        self.assertEqual(report["a2_replay"]["producer_sha256"], preflight.gate.live_a2_replay.PRODUCER_SHA256)
        self.assertEqual(report["a2_replay"]["raw_filename"], "raw.json")
        self.assertIn("raw_lanes", report["a2_replay"]["input_fields"])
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

    def test_v004_cpu_fields_match_all_ten_verifier_receipts(self):
        self.sample.manifests = {}
        reports = {}
        for fmt in preflight.gate.HOSTS:
            self.select(fmt)
            self.sample.manifests[fmt] = self.manifest
            report = reports[fmt] = self.run_preflight(release_version="0.0.4")
            self.assertEqual(report["required_collection_size"], 10)
            self.assertNotIn("required_collections", report)
            self.assertEqual([(r["sample_rate"], r["block_size"], r["instance_count"], r["a1_gpu_observation"])
                              for r in report["cells"]], [(44100, 32, 4, False), (48000, 128, 1, True)])
            self.assertNotIn("rendered_output_sha256", report["allowed_receipt_fields"])
            self.assertEqual("fixture_sha256" in report["required_receipt_fields"], fmt != "Standalone")
            self.assertEqual(set(report["required_collection_entry_fields"]), set(preflight.gate.ORDINARY_INPUTS))
        entries = self.sample.cpu_collection()
        self.assertEqual(preflight.gate.verify_collection(self.sample.approved, entries)["coverage_count"], 10)
        for entry in entries:
            receipt = json.loads(Path(entry["receipt"]).read_bytes())
            report = reports[receipt["format"]]
            required = set(report["required_receipt_fields"])
            if receipt["instance_count"] == 1:
                required.add("a1_gpu_observation")
            self.assertEqual(set(receipt), required)
            self.assertEqual(set(report["allowed_receipt_fields"]), required | {"render_source", "a1_gpu_observation"})

    def test_v004_rejects_generic_fixture_and_any_extra_a2_fields_even_repinned(self):
        generic = dict(self.sample.approval)
        del generic["a2_execution"]
        for fields in ({}, {"a2_execution": "cpu", "a2_extra": None},
                       {"a2_execution": "cpu", "a2_timing_manifest_sha256": "3" * 64},
                       {"a2_release_pair": self.sample.A2_PAIR, "a2_calibration_receipt_sha256": "2" * 64,
                        "a2_timing_manifest_sha256": "3" * 64}):
            for options in ({}, {"release_version": "0.0.4"}):
                with self.subTest(fields=fields, options=options):
                    self.sample.pin = samples.save(self.sample.approval_path, {**generic, **fields})
                    self.assertIn("a2_execution", self.run_preflight(blocked=True, **options)["reason"])

    def test_extra_provenance_rejected_after_repinning_for_both_versions(self):
        for version in ("0.0.4", "0.0.5"):
            if version == "0.0.5":
                self.prepare_v005()
            self.run_preflight(release_version=version)
            manifest = deepcopy(self.manifest)
            manifest["provenance"]["extra"] = "x"
            result = self.run_preflight(blocked=True, manifest=manifest, release_version=version)
            self.assertIn("unexpected fields in provenance", result["reason"])

    def test_v005_explicit_tiers_keep_all_cells_and_block_only_four_instance_standalone(self):
        self.prepare_v005()
        seen = {tier: set() for tier in ("A2Lite", "A2Full")}
        for fmt in preflight.gate.HOSTS:
            self.select(fmt)
            for tier, cells in seen.items():
                with self.subTest(fmt=fmt, tier=tier):
                    standalone = fmt == "Standalone"
                    report = self.run_preflight(release_version="0.0.5", a2_tier=tier, blocked_cells=standalone)
                    self.assertEqual(report["required_collection_size"], 90)
                    self.assertEqual(len(report["cells"]), 18)
                    self.assertEqual([c["status"] for c in report["required_collections"]],
                                     ["pending", "blocked", "blocked"])
                    self.assertEqual([c["blocked_cell_count"] for c in report["required_collections"]], [0, 9, 9])
                    self.assertTrue(report["a2_capture"]["required"])
                    self.assertEqual(report["a2_model_identity"]["tier"], tier)
                    if standalone:
                        self.assertIn("one-instance", report["manual_checklist"][2]["instruction"])
                        self.assertIn("four independent GPU processors in one app process", report["reason"])
                        self.assertIn("baseline only", report["reason"])
                    for row in report["cells"]:
                        cells.add((fmt, row["sample_rate"], row["block_size"], row["instance_count"]))
                        if standalone and row["instance_count"] == 4:
                            self.assertEqual(row["result"], "blocked")
                            self.assertEqual(row["reason"], report["reason"])
                        else:
                            self.assertEqual(row["result"], "pending")
                            self.assertNotIn("reason", row)
        for cells in seen.values():
            self.assertEqual(cells, preflight.gate.CELLS)

    def test_four_lane_standalone_marker_unblocks_only_its_own_tier_cells(self):
        self.prepare_v005()
        marker = b"\0" + preflight.QUAD_LANES_MARKER + b"\0"
        self.select("Standalone")
        for tier in ("A2Lite", "A2Full"):
            with self.subTest(tier=tier):
                self.repin("Standalone", marker)
                report = self.run_preflight(release_version="0.0.5", a2_tier=tier)
                self.assertEqual(report["status"], "ready_for_manual_observation")
                self.assertEqual(len(report["cells"]), 18)
                self.assertEqual({row["result"] for row in report["cells"]}, {"pending"})
                self.assertTrue(all("reason" not in row for row in report["cells"]))
                self.assertNotIn("reason", report)
                self.assertEqual([c["status"] for c in report["required_collections"]], ["pending"] * 3)
                self.assertEqual([c["blocked_cell_count"] for c in report["required_collections"]], [0, 0, 0])
                self.assertTrue(all("reason" not in c for c in report["required_collections"]))
                self.assertEqual(report["required_collection_size"], 90)
                self.assertNotIn("--a2-lanes", report["manual_checklist"][2]["instruction"])
                self.assertIn("four-instance row", report["manual_checklist"][2]["instruction"])
                for placeholder in ("pinned A2 model path", "fixture WAV path", "SHA-256", "evidence output directory", "new, nonexistent",
                                    "48000 Hz use the original pinned fixture", "44100 or 96000 Hz use the derived fixture"):
                    self.assertIn(placeholder, report["manual_checklist"][2]["instruction"])
                for row in report["cells"]:
                    if row["instance_count"] == 4:
                        args = shlex.split(row["launch_arguments"])
                        options = dict(zip(args[::2], args[1::2]))
                        self.assertEqual(options["--a2-lanes"], "4")
                        self.assertEqual(options["--a2-heard-lane"], "0")
                        self.assertEqual(options["--model"], "<pinned-a2-model>")
                        self.assertEqual(options["--a2-tier"], {"A2Lite": "lite", "A2Full": "full"}[tier])
                        self.assertEqual(options["--a2-gpu"], "on")
                        self.assertEqual(options["--a2-lane-fixture"], "<fixture-wav>")
                        self.assertEqual(options["--a2-lane-fixture-sha256"], "<fixture-sha256>")
                        self.assertEqual(options["--a2-lane-evidence"], "<evidence-directory>")
                    else:
                        self.assertNotIn("launch_arguments", row)
                self.assertTrue(any(row["instance_count"] == 1 for row in report["cells"]))
                self.assertNotIn("Use only the pending one-instance rows", report["manual_checklist"][2]["instruction"])
                self.assertEqual(report["standalone_four_lane"]["status"], "present_in_module")
                self.assertEqual(report["installed_module"]["sha256"], samples.digest(self.module))
                self.assertTrue(report["a2_capture"]["required"])

    def test_four_lane_cells_stay_blocked_without_the_exact_marker_in_the_standalone_module(self):
        self.prepare_v005()
        marker = preflight.QUAD_LANES_MARKER
        cases = {"absent": b"", "wrong version": marker.replace(b"v1", b"v2"), "truncated": marker[:-1],
                 "spaced": marker.replace(b".", b" "),
                 # Near matches that contain the marker as a substring must not unblock anything.
                 "bare substring": marker, "later version": b"\0" + marker + b"0\0",
                 "suffixed": b"\0" + marker + b"-disabled\0", "prefixed": b"\0no-" + marker + b"\0",
                 "duplicated": (b"\0" + marker + b"\0") * 2,
                 "extra substring": b"\0" + marker + b"\0x" + marker + b"0\0"}
        self.select("Standalone")
        for name, tail in cases.items():
            with self.subTest(case=name):
                self.repin("Standalone", tail)
                report = self.run_preflight(release_version="0.0.5", a2_tier="A2Lite", blocked_cells=True)
                blocked = [row for row in report["cells"] if row["result"] == "blocked"]
                self.assertEqual(len(blocked), 9)
                self.assertEqual([c["blocked_cell_count"] for c in report["required_collections"]], [0, 9, 9])
                self.assertNotIn("standalone_four_lane", report)
        # A plug-in module cannot vouch for the Standalone app, whatever bytes it carries.
        self.select("VST3")
        self.repin("VST3", marker)
        report = self.run_preflight(release_version="0.0.5", a2_tier="A2Lite")
        self.assertEqual([c["status"] for c in report["required_collections"]], ["pending", "blocked", "blocked"])
        self.assertNotIn("standalone_four_lane", report)

    def test_marker_is_the_exact_string_the_app_embeds_and_prints(self):
        header = (Path(__file__).resolve().parents[2] / "native/src/QuadProcessor.hpp").read_text()
        self.assertIn('inline constexpr char quadLanesMarkerStorage[] = "\\0%s";' % preflight.QUAD_LANES_MARKER.decode(), header)
        self.assertIn("quadLanesMarker = quadLanesMarkerStorage + 1;", header)
        main = (Path(__file__).resolve().parents[2] / "native/src/main.cpp").read_text()
        self.assertIn("std::cout << t3k::quadLanesMarker", main)

    def test_four_lane_marker_does_not_change_a_baseline_preflight(self):
        self.prepare_v005()
        self.select("Standalone")
        self.repin("Standalone", preflight.QUAD_LANES_MARKER)
        report = self.run_preflight(release_version="0.0.5")
        self.assertEqual(len(report["cells"]), 18)
        self.assertNotIn("a2_tier", report)
        self.assertEqual(report["required_collections"][0]["status"], "pending")
        self.assertEqual(report["required_collections"][0]["blocked_cell_count"], 0)
        self.assertIn("four app copies", report["manual_checklist"][2]["instruction"])

    def test_v004_cpu_manual_steps_match_each_format(self):
        dropped = ("measured latency", "output SHA-256")
        for fmt in preflight.gate.HOSTS:
            with self.subTest(fmt=fmt):
                self.select(fmt)
                listed = [row["instruction"] for row in self.run_preflight()["manual_checklist"]]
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
                result = self.run_preflight(blocked=True, manifest=manifest)
                if key == "present":
                    self.assertEqual(result["reason"], "reaper host missing or malformed")
                elif key in ("build", "bundle_id"):
                    self.assertEqual(result["reason"], "reaper host identity changed")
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
