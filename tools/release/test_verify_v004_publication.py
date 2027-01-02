"""Synthetic exact-release checks. No GitHub writes or publication evidence."""
from contextlib import redirect_stderr, redirect_stdout
from copy import deepcopy
import hashlib
import io
import json
from pathlib import Path
import subprocess
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

import validate_v004 as installer
import verify_v004_publication as gate
import stage_a2_calibration
from test_stage_a2_timing import DAWN
from test_validate_v004 import (preview_fixture, CalibrationFixture, MODEL, OS_BUILD, WRONG_M5_GPUS, calibrated_fixture,
                                calibration_targets, unchecked_gpu_identity, wrong_gpu_targets)


def tag_row(name="v0.0.4", kind="commit", sha="a" * 40):
    api = "https://api.github.com/repos/Generous-Corp/tone3000-on-pulp-native/git"
    return {"ref": f"refs/tags/{name}", "node_id": f"REF_{name}", "url": f"{api}/refs/tags/{name}",
            "object": {"type": kind, "sha": sha, "url": f"{api}/{kind}s/{sha}"}}


class Publication(CalibrationFixture, unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name).resolve()
        self.receipt = self.root / "approved.json"
        self.directory = self.root / "A2Calibration"
        self.directory.mkdir()
        self.record = {
            "schema": "tone3000.installer-validation.v2", "version": "0.0.4", "team": "D" * 10,
            "pace_verified_aax_sha256": "1" * 64, "pace_verified": True, "copy_protected": False,
            "bundle_sha256_by_format": {fmt: "1" * 64 for fmt in installer.BUNDLES.values()},
            "a2_release_pair": ["Mac17,7-26C62-lite.json", "Mac17,7-26C62-full.json"],
            "package_sha256": "f" * 64, "package_size": 23456, "source": "a" * 40,
            **installer.APPROVED_SDK._asdict(),
        }
        self.args = SimpleNamespace(**self.record)
        # A release with A2 on the GPU. CpuPublication covers this version's own setting.
        setting = patch.object(installer, "A2_ON_CPU", False)
        setting.start()
        self.addCleanup(setting.stop)
        reviewed = patch.dict(stage_a2_calibration.RELEASE_A2_PAIRS, {"0.0.4": ("Mac17,7-26C62-lite.json", "Mac17,7-26C62-full.json")})
        reviewed.start()
        self.addCleanup(reviewed.stop)
        # Exercise publication's pinned reads. Only the host checks use stand-ins.
        self.collections = {}
        for name in ("live", "lite", "full"):
            path = self.root / (name + ".json")
            path.write_text(json.dumps([name]))
            self.collections[name] = hashlib.sha256(path.read_bytes()).hexdigest()
        live = patch.object(gate.live_gate, "verify_collection", autospec=True)
        self.live = live.start()
        self.addCleanup(live.stop)
        self.prepare_evidence()
        self.tag = tag_row()
        root = "https://api.github.com/repos/Generous-Corp/tone3000-on-pulp-native/releases"
        checksum = b"f" * 64 + b"  TONE3000-0.0.4.pkg\n"
        self.release = {
            "id": 34, "url": root + "/34", "draft": True, "prerelease": False,
            "tag_name": "v0.0.4", "target_commitish": "a" * 40,
            "assets": [
                {"id": 35, "url": root + "/assets/35", "name": "TONE3000-0.0.4.pkg",
                 "size": 23456, "state": "uploaded", "digest": "sha256:" + "f" * 64},
                {"id": 36, "url": root + "/assets/36", "name": "TONE3000-0.0.4.pkg.sha256",
                 "size": len(checksum), "state": "uploaded", "digest": "sha256:" + hashlib.sha256(checksum).hexdigest()},
            ],
        }

    def prepare_evidence(self, *, dawn=DAWN, inputs=None):
        self.dawn = dawn
        self.records, _ = calibrated_fixture(self.root, self.args, "provider-1", dawn, inputs=inputs)
        self.pin_evidence()

    def pin_evidence(self, staging=None):
        for name, data in self.records.items():
            (self.directory / name).write_bytes(data)
        timing = self.args.a2_timing_manifest.read_bytes()
        self.args.a2_timing_manifest_sha256 = hashlib.sha256(timing).hexdigest()
        self.write_receipt(staging)
        self.record.update(a2_calibration_receipt_sha256=self.args.a2_calibration_receipt_sha256,
                           a2_timing_manifest_sha256=self.args.a2_timing_manifest_sha256)
        self.receipt.write_text(json.dumps(self.record))
        self.pin = hashlib.sha256(self.receipt.read_bytes()).hexdigest()

    def arguments(self, phase, calibration, timing):
        return ["--phase", phase, "--receipt", str(self.receipt), "--receipt-sha256", self.pin,
                "--a2-calibration-receipt", str(self.args.a2_calibration_receipt),
                "--a2-calibration-provider-build", self.args.a2_calibration_provider_build,
                "--a2-calibration-dir", str(self.directory),
                "--a2-timing-manifest", str(self.args.a2_timing_manifest),
                "--a2-calibration-receipt-sha256", calibration, "--a2-timing-manifest-sha256", timing,
                "--live-collection", str(self.root / "live.json"), "--live-collection-sha256", self.collections["live"],
                "--a2-lite-collection", str(self.root / "lite.json"), "--a2-lite-collection-sha256", self.collections["lite"],
                "--a2-full-collection", str(self.root / "full.json"), "--a2-full-collection-sha256", self.collections["full"],
                "--release-id", "34", "--package-id", "35", "--checksum-id", "36"]

    def check(self, release, refs, phase="draft", reject=False, calibration=None, timing=None):
        if calibration is None:
            calibration = self.args.a2_calibration_receipt_sha256
        if timing is None:
            timing = self.args.a2_timing_manifest_sha256
        argv = self.arguments(phase, calibration, timing)
        replies = [json.dumps(refs), json.dumps(release)]
        with patch.object(subprocess, "check_output", side_effect=replies) as api, redirect_stdout(io.StringIO()) as out:
            if reject:
                with self.assertRaisesRegex(SystemExit, "FAIL:" if reject is True else reject):
                    gate.main(argv)
                self.assertEqual(out.getvalue(), "")
                return api.call_count
            gate.main(argv)
            result = json.loads(out.getvalue())
        repo = "repos/Generous-Corp/tone3000-on-pulp-native"
        self.assertEqual([c.args[0] for c in api.call_args_list],
                         [["ghread", "api", f"{repo}/git/matching-refs/tags/v0.0.4"],
                          ["ghread", "api", f"{repo}/releases/34"]])
        self.assertEqual((result["phase"], result["release_id"], result["receipt_sha256"]), (phase, 34, self.pin))
        self.assertEqual(result["a2_calibration_receipt_sha256"], calibration)
        self.assertEqual(result["a2_timing_manifest_sha256"], timing)
        self.assertEqual(result["live_collection_sha256"], self.collections["live"])
        self.assertEqual(result["a2_lite_collection_sha256"], self.collections["lite"])
        self.assertEqual(result["a2_full_collection_sha256"], self.collections["full"])
        self.assertEqual({item[0] for item in result["assets"].values()}, {35, 36})

    def assert_local_failure(self, reason):
        for phase in ("draft", "public"):
            with self.subTest(phase=phase):
                self.assertEqual(self.check(dict(self.release, draft=phase == "draft"),
                                            [self.tag], phase, reject=reason), 0)

    def test_preview_receipt_cannot_enter_the_strict_route(self):
        # Even a repinned receipt with every strict input supplied cannot switch class.
        self.receipt.write_text(json.dumps(dict(self.record, release_class="preview")))
        self.pin = hashlib.sha256(self.receipt.read_bytes()).hexdigest()
        self.assert_local_failure("installer release class mismatch")

    def test_private_nam_errors_are_role_only(self):
        model = self.root / "private-model-canary.nam"

        def check_nam(*args, **kwargs):
            if kwargs.get("a2_tier") == "A2Lite":
                gate.live_gate.read_a2_nam(model, gate.live_gate.A2_MODEL_SHA256)

        self.live.side_effect = check_nam
        for missing, message in ((True, "expected a physical A2 NAM path"),
                                 (False, "expected a single-link regular file for A2 NAM")):
            with self.subTest(missing=missing):
                if not missing:
                    model.mkdir()
                with self.assertRaisesRegex(ValueError, "^" + message + "$"):
                    check_nam(a2_tier="A2Lite")
                self.assert_local_failure("^FAIL: " + message + "$")

    def test_calibration_filename_is_never_printed(self):
        from contextlib import contextmanager

        @contextmanager
        def short_read(directory, name):
            with stage_a2_calibration.open_file(directory, name) as (_, info):
                yield io.BytesIO(b""), info

        with patch.object(gate, "open_file", short_read):
            self.assert_local_failure("^FAIL: A2 record changed while reading$")
        path = self.directory / next(iter(self.records))
        path.write_bytes(b"")
        self.assert_local_failure("^FAIL: invalid A2 calibration record$")

    def test_installer_receipt_limit_precedes_any_read(self):
        oversized = self.receipt.read_bytes().ljust(4 * 1024 * 1024 + 1)
        self.receipt.write_bytes(oversized)
        self.pin = hashlib.sha256(oversized).hexdigest()
        with patch.object(Path, "read_bytes", side_effect=AssertionError("unbounded receipt read")), \
                patch("os.fdopen", side_effect=AssertionError("opened oversized receipt")):
            self.assert_local_failure("^FAIL: installer receipt is too large or changed while reading$")

    def test_publication_only_preserves_exact_live_diagnostics(self):
        for reason in ("host app identity changed", "raw A2 lane export reused across cells"):
            with self.subTest(reason=reason):
                self.live.side_effect = ValueError(reason)
                self.assert_local_failure("^FAIL: " + reason + "$")
                self.live.side_effect = ValueError(reason + " private-canary")
                self.assert_local_failure("^FAIL: invalid or unavailable live evidence$")

    def test_publication_sanitizes_nested_evidence_errors(self):
        for error in (ValueError("invalid /private/model.nam"), OSError("private-model-canary.nam"),
                      ValueError("the original frames must be a whole number, not 'private-take-canary.wav'")):
            with self.subTest(error=type(error).__name__):
                self.live.side_effect = error
                self.assert_local_failure("^FAIL: invalid or unavailable live evidence$")

    def assert_cli_usage_failure(self, argv, text):
        error = io.StringIO()
        with patch.object(subprocess, "check_output") as api, redirect_stderr(error), \
                self.assertRaises(SystemExit) as raised:
            gate.main(argv)
        self.assertEqual(raised.exception.code, 2)
        self.assertIn(text, error.getvalue())
        api.assert_not_called()

    def test_v004_receipt_cannot_be_verified_as_v005(self):
        with patch.object(subprocess, "check_output") as api, redirect_stderr(io.StringIO()), \
                self.assertRaisesRegex(SystemExit, "requested release 0.0.5"):
            gate.main([*self.arguments("draft", self.args.a2_calibration_receipt_sha256,
                                      self.args.a2_timing_manifest_sha256),
                       "--release-version", "0.0.5"])
        api.assert_not_called()

    def test_repinned_receipt_cannot_override_the_selected_release(self):
        for version in ("0.0.4", "0.0.5"):
            for override in ("0.0.4", "0.0.5"):
                with self.subTest(version=version, override=override):
                    self.receipt.write_text(json.dumps(dict(self.record, version=version,
                                                           release_version=override)))
                    self.pin = hashlib.sha256(self.receipt.read_bytes()).hexdigest()
                    argv = self.arguments("draft", self.args.a2_calibration_receipt_sha256,
                                          self.args.a2_timing_manifest_sha256)
                    with patch.object(gate, "github") as api, \
                            self.assertRaisesRegex(SystemExit, "unexpected installer release_version override"):
                        gate.main([*argv, "--release-version", version])
                    api.assert_not_called()

    def test_duplicate_release_version_is_rejected_by_both_parsers(self):
        argv = self.arguments("draft", self.args.a2_calibration_receipt_sha256,
                              self.args.a2_timing_manifest_sha256)
        for first in ("0.0.4", "0.0.5"):
            for last in ("0.0.4", "0.0.5"):
                invalid = ["--release-version", first, *argv, f"--release-version={last}"]
                with self.subTest(first=first, last=last), patch.object(gate, "github") as api:
                    # Neither parser may rely on the other to reject ambiguity.
                    with patch.object(gate, "publication_parser") as final:
                        self.assert_cli_usage_failure(invalid, "duplicate --release-version")
                        final.assert_not_called()
                    for cpu in (False, True):
                        error = io.StringIO()
                        with redirect_stderr(error), self.assertRaises(SystemExit) as failure:
                            gate.publication_parser(cpu).parse_args(invalid)
                        self.assertEqual(failure.exception.code, 2)
                        self.assertIn("duplicate --release-version", error.getvalue())
                    api.assert_not_called()

    def test_v005_publication_matches_verified_dawn_and_installer(self):
        stamps = gate.APPROVED_SDK_STAMPS_V005
        self.assertEqual(stamps, ("1.333.0", "ea830d94af0ac49c5d88d86804153b318785a8be",
                                  "34b40be8613254ef6e726db2c1f856707f9fbfb5"))
        self.assertEqual(stamps[:2], (installer.APPROVED_SDK_V005.sdk, installer.APPROVED_SDK_V005.pulp))

    def test_unapproved_v005_sdk_stays_blocked_before_publication(self):
        self.receipt.write_text(json.dumps(dict(self.record, version="0.0.5")))
        self.pin = hashlib.sha256(self.receipt.read_bytes()).hexdigest()
        with patch.object(subprocess, "check_output") as api, redirect_stderr(io.StringIO()), \
                self.assertRaisesRegex(SystemExit, "approved SDK pin for installer 0.0.5"):
            gate.main([*self.arguments("draft", self.args.a2_calibration_receipt_sha256,
                                      self.args.a2_timing_manifest_sha256),
                       "--release-version", "0.0.5"])
        api.assert_not_called()

    def test_successor_cannot_inherit_an_earlier_dawn_approval(self):
        # The fixture deliberately reuses historical SDK data. Even a matching
        # archive approval cannot carry the historical Dawn approval forward.
        self.receipt.write_text(json.dumps(dict(self.record, version="0.0.5")))
        self.pin = hashlib.sha256(self.receipt.read_bytes()).hexdigest()
        args = self.arguments("public", self.args.a2_calibration_receipt_sha256,
                              self.args.a2_timing_manifest_sha256) + ["--release-version", "0.0.5"]
        with patch.object(installer, "A2_ON_CPU", True), \
                patch.object(installer, "APPROVED_SDK_V005", installer.APPROVED_SDK), \
                patch.object(subprocess, "check_output") as api:
            with self.assertRaisesRegex(SystemExit, "approved SDK version, Pulp source and Dawn revision"):
                gate.main(args)
            api.assert_not_called()

    def test_successor_accepts_only_verified_dawn_with_corrected_assets(self):
        self.record.update(version="0.0.5", **installer.APPROVED_SDK_V005._asdict())
        self.args = SimpleNamespace(**self.record)

        def public_args(dawn):
            # Rehash both records and every dependent receipt, even for the
            # substituted revision. Internal consistency alone must not pass.
            self.prepare_evidence(dawn=dawn)
            return [*self.arguments("public", self.args.a2_calibration_receipt_sha256,
                                    self.args.a2_timing_manifest_sha256), "--release-version", "0.0.5"]

        with patch.object(subprocess, "check_output") as api:
            with self.assertRaisesRegex(SystemExit, "approved SDK.*Dawn"):
                gate.main(public_args("e" * 40))
            api.assert_not_called()
            args = public_args(gate.APPROVED_SDK_STAMPS_V005[2])
            release = deepcopy(self.release)
            release.update(draft=False, tag_name="v0.0.5-r1")
            refs = json.dumps([tag_row("v0.0.5-r1")])
            api.side_effect = [refs, json.dumps(release)]
            with self.assertRaisesRegex(SystemExit, "asset inventory changed"):
                gate.main(args)
            package = "TONE3000-0.0.5.pkg"
            checksum = (self.record["package_sha256"] + "  " + package + "\n").encode()
            release["assets"][0]["name"] = package
            release["assets"][1].update(name=package + ".sha256", size=len(checksum),
                                        digest="sha256:" + hashlib.sha256(checksum).hexdigest())
            for invalid in (tag_row("v0.0.5-r1", kind="tag"),
                            tag_row("v0.0.5-r1", sha="b" * 40), tag_row("v0.0.5-r10")):
                api.side_effect = [json.dumps([invalid])]
                with self.subTest(ref=invalid), self.assertRaisesRegex(
                        SystemExit, "tag does not match approved source"):
                    gate.main(args)
            for invalid in (dict(release, tag_name="v0.0.5"), dict(release, prerelease=True),
                            dict(release, target_commitish="b" * 40)):
                api.side_effect = [refs, json.dumps(invalid)]
                with self.subTest(release=invalid), self.assertRaisesRegex(
                        SystemExit, "release identity or state changed"):
                    gate.main(args)
            # A not-yet-tagged draft must use the same corrected reference.
            draft_args = self.arguments("draft", self.args.a2_calibration_receipt_sha256,
                                        self.args.a2_timing_manifest_sha256) + ["--release-version", "0.0.5"]
            for tag in ("v0.0.5", "v0.0.5-r1"):
                api.side_effect = ["[]", json.dumps(dict(release, draft=True, tag_name=tag))]
                if tag == "v0.0.5":
                    with self.assertRaisesRegex(SystemExit, "release identity or state changed"):
                        gate.main(draft_args)
                else:
                    with redirect_stdout(io.StringIO()) as out:
                        gate.main(draft_args)
                    self.assertEqual(json.loads(out.getvalue())["tag"], tag)
                    self.assertEqual(api.call_args_list[-2].args[0][-1],
                                     gate.REPO + "/git/matching-refs/tags/v0.0.5-r1")
            self.live.reset_mock()
            api.side_effect = [refs, json.dumps(release)]
            with redirect_stdout(io.StringIO()) as out:
                gate.main(args)
            result = json.loads(out.getvalue())
            self.assertEqual(result["tag"], "v0.0.5-r1")
            self.assertEqual(set(result["assets"]), {package, package + ".sha256"})
            self.assertEqual(api.call_args_list[-2].args[0][-1], gate.REPO + "/git/matching-refs/tags/v0.0.5-r1")
            self.assertEqual([c.kwargs.get("a2_tier") for c in self.live.call_args_list],
                             [None, "A2Lite", "A2Full"])

    def test_v005_requires_complete_gpu_evidence_and_rejects_cpu_evidence(self):
        self.receipt.write_text(json.dumps(dict(self.record, version="0.0.5")))
        self.pin = hashlib.sha256(self.receipt.read_bytes()).hexdigest()
        argv = self.arguments("draft", self.args.a2_calibration_receipt_sha256,
                              self.args.a2_timing_manifest_sha256) + ["--release-version", "0.0.5"]
        missing = argv[:]
        index = missing.index("--a2-full-collection")
        del missing[index:index + 2]
        self.assert_cli_usage_failure(missing, "--a2-full-collection")
        mixed = [*argv, "--a2-cpu-report", str(self.root / "cpu.json"),
                 "--a2-cpu-report-sha256", "1" * 64, "--a2-cpu-check-sha256", "2" * 64]
        with patch.object(installer, "A2_ON_CPU", True), \
                patch.object(installer, "APPROVED_SDK_V005", installer.APPROVED_SDK), \
                patch.object(gate, "github") as api, \
                self.assertRaisesRegex(SystemExit, "cannot stand in"):
            gate.main(mixed)
        api.assert_not_called()

    def test_a_live_collection_that_does_not_pass_stops_before_github(self):
        for index in range(3):
            with self.subTest(collection=index):
                self.live.side_effect = ([None] * index + [ValueError("incomplete release matrix")]) * 2
                self.assert_local_failure("incomplete release matrix")

    def test_gpu_checks_the_ordinary_matrix_and_both_tiers_against_one_installer(self):
        for phase in ("draft", "public"):
            self.live.reset_mock()
            with patch.object(gate.live_gate, "read_installer", wraps=gate.live_gate.read_installer) as read:
                self.check(dict(self.release, draft=phase == "draft"), [self.tag], phase)
            read.assert_called_once_with(self.receipt, self.pin, release_version=self.record["version"])
            ordinary, lite, full = self.live.call_args_list
            approved, entries = ordinary.args
            self.assertEqual(vars(approved), self.record)
            self.assertEqual((entries, ordinary.kwargs), (["live"], {}))
            for check, tier, name in ((lite, "A2Lite", "lite"), (full, "A2Full", "full")):
                self.assertIs(check.args[0], approved)
                self.assertEqual((check.args[1], check.kwargs["a2_tier"]), ([name], tier))
                evidence = check.kwargs["evidence"]
                self.assertEqual(evidence.a2_calibration_dir, self.directory)
                for field in ("a2_calibration_receipt", "a2_calibration_provider_build",
                              "a2_calibration_receipt_sha256", "a2_timing_manifest", "a2_timing_manifest_sha256"):
                    self.assertEqual(getattr(evidence, field), getattr(self.args, field))

    def test_each_collection_pin_is_checked_before_github(self):
        for name in self.collections:
            with self.subTest(collection=name):
                path = self.root / (name + ".json")
                original = path.read_bytes()
                path.write_bytes(original + b" ")
                self.assert_local_failure("SHA-256 mismatch")
                path.write_bytes(original)

    def test_evidence_options_required_exactly_once(self):
        with patch.object(gate, "verify", side_effect=AssertionError), redirect_stderr(io.StringIO()):
            for phase, other_phase in (("draft", "public"), ("public", "draft")):
                argv = self.arguments(phase, self.args.a2_calibration_receipt_sha256,
                                      self.args.a2_timing_manifest_sha256)
                for i in range(0, len(argv), 2):
                    flag, value = argv[i:i + 2]
                    other = "99" if flag.endswith("-id") else "e" * 64
                    if flag == "--phase":
                        other = other_phase
                    cases = {"missing": argv[:i] + argv[i + 2:], "repeated": argv + [flag, value],
                             "conflict first": [flag, other] + argv, "conflict last": argv + [flag, other]}
                    for case, invalid in cases.items():
                        with self.subTest(phase=phase, option=flag, case=case):
                            with self.assertRaises(SystemExit) as error:
                                gate.main(invalid)
                            self.assertEqual(error.exception.code, 2)

    def test_repinned_coordinated_dawn_substitution_stops_before_github(self):
        # Regenerate both records, both manifests and both receipts with the
        # substitute stamp while keeping the official SDK and source unchanged.
        self.prepare_evidence(dawn="e" * 40)
        self.assert_local_failure("approved SDK.*Dawn")

    def test_dawn_stamp_does_not_carry_over_to_another_sdk_or_source(self):
        approved = installer.APPROVED_SDK
        for changed in (approved._replace(sdk="9.9.9"), approved._replace(pulp="b" * 40)):
            with self.subTest(sdk=changed.sdk, pulp=changed.pulp), patch.object(installer, "APPROVED_SDK", changed):
                self.record.update(changed._asdict())
                self.args = SimpleNamespace(**self.record)
                self.prepare_evidence()
                self.assert_local_failure("approved SDK.*Dawn")

    def test_repinned_full_worker_exclusions_and_unusable_gap(self):
        path = self.args.a2_timing_manifest
        original = path.read_bytes()
        for index in (*range(9), "all", "gap"):
            with self.subTest(shape=index):
                manifest = json.loads(original)
                full = manifest["records"][1]
                self.assertEqual(full["filename"], self.record["a2_release_pair"][1])
                rows = full["timings"]
                if index == "gap":
                    rows[0]["four"]["shortest_outer_gap_ns"] = 1
                else:
                    for row in (rows if index == "all" else [rows[index]]):
                        del row["single"], row["four"]
                        row["worker_unavailable_sha256"] = "e" * 64
                path.write_text(json.dumps(manifest))
                self.pin_evidence()
                self.assert_local_failure("no selectable timing window" if index == "all" else "Lite/Full pair")

    def test_failed_original_cell_cannot_ship(self):
        self.prepare_evidence(inputs=calibration_targets((MODEL, OS_BUILD, "full")))
        self.assert_local_failure("Lite/Full pair")

    def test_repinned_timing_must_match_staging_record_pins(self):
        path = self.args.a2_timing_manifest
        manifest = json.loads(path.read_bytes())
        manifest["records"][1]["sha256"] = "e" * 64
        path.write_text(json.dumps(manifest))
        self.pin_evidence()
        self.assert_local_failure("manifest and pin digest mismatch")

    def test_changed_evidence_bytes(self):
        for path, reason in ((self.args.a2_calibration_receipt, "receipt SHA-256 mismatch"),
                             (self.args.a2_timing_manifest, "manifest SHA-256 mismatch"),
                             (self.directory / self.record["a2_release_pair"][1], "record hash mismatch")):
            with self.subTest(path=path):
                data = path.read_bytes()
                # Keep the record size unchanged so the digest must catch it.
                path.write_bytes(data[::-1])
                self.assert_local_failure(reason)
                path.write_bytes(data)

    def test_duplicate_missing_or_inconsistent_calibration(self):
        for case, reason in (("duplicate", "duplicate A2 calibration record"), ("size", "inventory mismatch"),
                             ("dawn", "Pulp and Dawn revisions"), ("sdk", "receipt provenance")):
            with self.subTest(case=case):
                staging = json.loads(self.receipt_bytes())
                if case == "duplicate":
                    staging["records"].append(staging["records"][0])
                elif case == "size":
                    staging["formats"][-1]["records"][0]["size_bytes"] += 1
                elif case == "dawn":
                    staging["dawn_revision"] = "e" * 40
                else:
                    staging["sdk_version"] = "9.9.8"
                self.pin_evidence(json.dumps(staging).encode())
                self.assert_local_failure(reason)
        self.pin_evidence()
        (self.directory / self.record["a2_release_pair"][1]).unlink()
        self.assert_local_failure("inventory mismatch")

    def test_consistently_pinned_alternative_pair_is_not_publishable(self):
        self.args.a2_calibration_dir = self.directory
        gate.verify_a2_pair(self.args, self.record, "0.0.4")  # reviewed M5 control
        other = ["Mac9,6-25A100a-lite.json", "Mac9,6-25A100a-full.json"]
        for path in self.directory.iterdir():
            path.unlink()
        self.record["a2_release_pair"] = other
        self.prepare_evidence(inputs=calibration_targets(("Mac9,6", "25A100a", None)))
        with self.assertRaisesRegex(ValueError, "inventory must be exactly"):
            gate.verify_a2_pair(self.args, self.record, "0.0.4")
        # Evidence is otherwise publishable when this synthetic target is reviewed.
        with patch.dict(stage_a2_calibration.RELEASE_A2_PAIRS, {"0.0.4": tuple(other)}):
            gate.verify_a2_pair(self.args, self.record, "0.0.4")
        # Isolate the receipt reader from both subsequent publication guards.
        with patch.object(gate, "require_release_pair", lambda *args: None), \
                patch.object(gate, "RELEASE_A2_PAIRS", {"0.0.4": tuple(other)}):
            with self.assertRaisesRegex(ValueError, "inventory must be exactly"):
                gate.verify_a2_pair(self.args, self.record, "0.0.4")
        # Independently exercise the publication-level guards beyond receipt parsing.
        with patch.object(stage_a2_calibration, "require_release_pair", lambda *args: None):
            with self.assertRaisesRegex(ValueError, "inventory must be exactly"):
                gate.verify_a2_pair(self.args, self.record, "0.0.4")
            with patch.object(gate, "require_release_pair", lambda *args: None):
                with self.assertRaisesRegex(ValueError, "not the reviewed calibration pair"):
                    gate.verify_a2_pair(self.args, self.record, "0.0.4")

    def test_stale_or_ineligible_pair_stops_before_github(self):
        lite, full = self.record["a2_release_pair"]
        for pair in (None, [lite], [full, full], [lite, "Mac17,7-26C63-full.json"],
                     [lite, "Mac9,6-25A100a-full.json"], ["bad-lite.json", "bad-full.json"],
                     ["Mac9,6-25A100a-lite.json", "Mac9,6-25A100a-full.json"],
                     ["MacBookPro18,4-26C62-lite.json", "MacBookPro18,4-26C62-full.json"]):
            record = dict(self.record, a2_release_pair=pair)
            if pair is None:
                del record["a2_release_pair"]  # Legacy receipt with both valid independent pins.
            self.receipt.write_text(json.dumps(record))
            self.pin = hashlib.sha256(self.receipt.read_bytes()).hexdigest()
            for phase in ("draft", "public"):
                with self.subTest(pair=pair, phase=phase):
                    self.assertEqual(self.check(dict(self.release, draft=phase == "draft"),
                                                [self.tag], phase, reject=True), 0)

    def test_m5_names_with_another_gpu_identity_stop_before_github(self):
        for gpu in WRONG_M5_GPUS:
            with unchecked_gpu_identity():
                self.prepare_evidence(inputs=wrong_gpu_targets(**gpu))
            for phase in ("draft", "public"):
                with self.subTest(gpu=gpu, phase=phase):
                    self.assertEqual(self.check(dict(self.release, draft=phase == "draft"),
                                                [self.tag], phase, reject="target GPU"), 0)

    def test_rehearsal_without_calibration_stops_before_github(self):
        record = self.record.copy()
        record.pop("a2_calibration_receipt_sha256", None)
        self.receipt.write_text(json.dumps(record))
        self.pin = hashlib.sha256(self.receipt.read_bytes()).hexdigest()
        for phase in ("draft", "public"):
            with self.subTest(phase=phase):
                self.assertEqual(self.check(dict(self.release, draft=phase == "draft"),
                                            [self.tag], phase=phase, reject=True), 0)

    def test_calibration_mismatch_or_invalid_pin_stops_before_github(self):
        approved = self.args.a2_calibration_receipt_sha256
        for digest in ("", "0" * 64, "A" * 64, "2" * 63, "3" * 64, True, None):
            record = dict(self.record, a2_calibration_receipt_sha256=digest)
            self.receipt.write_text(json.dumps(record))
            self.pin = hashlib.sha256(self.receipt.read_bytes()).hexdigest()
            for phase in ("draft", "public"):
                for expected in ([approved, digest] if isinstance(digest, str) else [approved]):
                    with self.subTest(digest=digest, phase=phase, expected=expected):
                        self.assertEqual(self.check(dict(self.release, draft=phase == "draft"),
                                                    [self.tag], phase, True, expected), 0)

    def test_missing_invalid_or_different_timing_pin_stops_before_github(self):
        approved = self.args.a2_timing_manifest_sha256
        for digest in ("", "0" * 64, "A" * 64, "4" * 63, "3" * 64, True, None):
            record = dict(self.record, a2_timing_manifest_sha256=digest)
            if digest is None:
                del record["a2_timing_manifest_sha256"]
            self.receipt.write_text(json.dumps(record))
            self.pin = hashlib.sha256(self.receipt.read_bytes()).hexdigest()
            for phase in ("draft", "public"):
                for pin in ([approved, digest] if isinstance(digest, str) else [approved]):
                    with self.subTest(digest=digest, phase=phase, pin=pin):
                        self.assertEqual(self.check(dict(self.release, draft=phase == "draft"),
                                                    [self.tag], phase, reject=True, timing=pin), 0)

    def test_pinned_rehearsal_sdk_cannot_qualify_by_adding_a_digest(self):
        rehearsal = installer.APPROVED_SDK._replace(sdk="1.319.0")
        self.receipt.write_text(json.dumps(dict(self.record, sdk="1.319.0")))
        self.pin = hashlib.sha256(self.receipt.read_bytes()).hexdigest()
        with patch.object(installer, "APPROVED_SDK", rehearsal):
            self.assert_local_failure("held Pulp SDK version")

    def test_legacy_or_unverified_aax_stops_before_github(self):
        for invalid in ({"schema": "tone3000.installer-validation.v1"},
                        {"schema": "tone3000.installer-inspection.v1"},
                        {"bundle_sha256_by_format": {"AAX": "1" * 64}},
                        {"bundle_sha256_by_format": {fmt: "2" * 64 for fmt in installer.BUNDLES.values()}},
                        {"pace_verified": None}, {"pace_verified": False}, {"pace_verified": 1},
                        {"copy_protected": True}, {"copy_protected": 0},
                        {"pace_verified_aax_sha256": None}, {"pace_verified_aax_sha256": True},
                        {"pace_verified_aax_sha256": "0" * 64}, {"pace_verified_aax_sha256": "abc"}):
            record = {**self.record, **invalid}
            for field, value in invalid.items():
                if value is None:
                    record.pop(field)
            self.receipt.write_text(json.dumps(record))
            self.pin = hashlib.sha256(self.receipt.read_bytes()).hexdigest()
            for phase in ("draft", "public"):
                with self.subTest(invalid=invalid, phase=phase):
                    release = dict(self.release, draft=phase == "draft")
                    self.assertEqual(0, self.check(release, [self.tag], phase=phase, reject=True))

    def test_exact_draft_and_public_identities(self):
        self.check(self.release, [])
        self.check(self.release, [self.tag])
        public = dict(self.release, draft=False)
        self.check(public, [self.tag], phase="public")
        self.check(public, [], phase="public", reject=True)
        self.check(self.release, [tag_row(sha="b" * 40)], reject=True)
        self.check(self.release, [self.tag, self.tag], reject=True)

    def test_valid_prefix_neighbors_do_not_stand_in_for_the_exact_tag(self):
        neighbors = [tag_row("v0.0.4-rc.1", kind="tag"), tag_row("v0.0.40", sha="b" * 40)]
        self.check(self.release, neighbors)
        public = dict(self.release, draft=False)
        self.check(public, neighbors, phase="public", reject=True)
        self.check(public, [*neighbors, self.tag], phase="public")
        self.check(public, [tag_row(kind="tag")], phase="public", reject=True)

    def test_malformed_tag_rows_fail_before_release_lookup_in_both_phases(self):
        neighbor = tag_row("v0.0.4-rc.1")
        public = dict(self.release, draft=False)
        bad_rows = [
            None, [], {}, {"ref": None}, dict(self.tag, ref=None), dict(neighbor, ref=17),
            tag_row("v0.0.3"), tag_row("v0.0.4..1"), tag_row("v0.0.4/"), tag_row("v0.0.4.lock"),
            dict(neighbor, node_id=None), dict(neighbor, url=self.tag["url"]),
            {"ref": neighbor["ref"]}, dict(neighbor, object=None), dict(neighbor, object=[]),
            dict(neighbor, object={}), dict(neighbor, object=dict(neighbor["object"], url="other")),
            tag_row("v0.0.4-rc", kind="other"), tag_row("v0.0.4-rc", sha=None),
            tag_row("v0.0.4-rc", sha="b" * 39), tag_row("v0.0.4-rc", sha="0" * 40),
        ]
        for bad_response in (None, {}, "[]"):
            self.assertEqual(self.check(self.release, bad_response, reject=True), 1)
            self.assertEqual(self.check(public, bad_response, phase="public", reject=True), 1)
        for bad in bad_rows:
            with self.subTest(row=bad, phase="draft"):
                self.assertEqual(self.check(self.release, [bad], reject=True), 1)
            with self.subTest(row=bad, phase="public"):
                self.assertEqual(self.check(public, [self.tag, bad], phase="public", reject=True), 1)
        aliased = dict(neighbor, node_id=self.tag["node_id"])
        self.assertEqual(self.check(self.release, [aliased, self.tag], reject=True), 1)
        self.assertEqual(self.check(public, [self.tag, aliased], phase="public", reject=True), 1)
        self.assertEqual(self.check(self.release, [neighbor, neighbor], reject=True), 1)
        self.assertEqual(self.check(public, [neighbor, neighbor, self.tag], phase="public", reject=True), 1)

    def test_excessive_receipt_nesting_fails_cleanly_before_api_access(self):
        raw = b"[" * 10000 + b"0" + b"]" * 10000
        self.receipt.write_bytes(raw)
        self.pin = hashlib.sha256(raw).hexdigest()
        self.assert_local_failure("FAIL: .*nesting")

    def test_receipt_nesting_boundary_is_enforced_before_publication(self):
        def receipt_with_depth(depth):
            nested = 0
            for _ in range(depth - 1):
                nested = {"nested": nested}
            return {**self.record, "nested": nested}

        for depth, reason in ((128, None), (129, "FAIL: .*nesting")):
            with self.subTest(depth=depth):
                self.receipt.write_text(json.dumps(receipt_with_depth(depth)))
                self.pin = hashlib.sha256(self.receipt.read_bytes()).hexdigest()
                if reason is None:
                    self.check(self.release, [])
                else:
                    self.assertEqual(self.check(self.release, [], reject=reason), 0)

    def test_otherwise_valid_receipt_change_rejected_before_api_access(self):
        self.receipt.write_text(json.dumps(dict(self.record, team="E" * 10)))
        self.assertEqual(self.check(self.release, [], reject=True), 0)

    def test_repinned_held_or_substituted_sdk_rejected_before_api_access(self):
        for changes in ({"sdk": "9.9.8"}, {"pulp": "e" * 40}, {"sdk_archive_sha256": "1" * 64},
                        {"vellum_version": "0.2.14"}, {"vellum_archive_sha256": "2" * 64},
                        {"sdk": "1.314.0"}, {"sdk": "1.314.1"}, {"sdk": "1.316.0"},
                        {"sdk": "1.317.0"}, {"sdk": "1.318.0"}, {"sdk": "1.319.0"},
                        {"sdk": "1.320.0"},
                        {"sdk_archive_sha256": "b5ec0380491de70abaebb54f9d39ad5b7c513cead557977d84467c77858830be"},
                        {"sdk_archive_sha256": "1e0cb1621e52b3e331ce1e138ed558a8c07481e582a589500b1a8dfb5280a406"},
                        {"sdk_archive_sha256": "7c5a5f2c3a2ff05ebe037586f76ac967ba5624e168456e5e8f1df4ea12ca3fdc"},
                        {"sdk_archive_sha256": "c04dbae12f9f8ef961101a8835a930eb056aee3ef7b924d7a1242ff79c8d9d2e"},
                        {"sdk_archive_sha256": "345f6f49787806f93ee887b339220e9322266afdf10b85db0eda626fcca10fac"},
                        {"sdk_archive_sha256": "fed648cea434423c072c1001e3a9b9f7bb7e38090e9ddc46fe4007a3ad9ec9a5"}):
            with self.subTest(changes=changes):
                self.receipt.write_text(json.dumps(dict(self.record, **changes)))
                self.pin = hashlib.sha256(self.receipt.read_bytes()).hexdigest()
                self.assertEqual(self.check(self.release, [], reject=True), 0)
                self.assertEqual(self.check(dict(self.release, draft=False), [self.tag],
                                            phase="public", reject=True), 0)

    def test_replaced_draft_or_asset_never_permits_promotion(self):
        for field, value in (("id", 99), ("url", "other"), ("draft", False), ("tag_name", "v0.0.3"),
                             ("prerelease", True), ("target_commitish", "main")):
            with self.subTest(field=field):
                self.check(dict(self.release, **{field: value}), [], reject=True)
        for index in (0, 1):
            for field, value in (("id", 97), ("name", "replacement"), ("size", 9), ("state", "new"),
                                 ("digest", "sha256:" + "0" * 64), ("url", "other")):
                with self.subTest(asset=index, field=field):
                    release = deepcopy(self.release)
                    release["assets"][index][field] = value
                    self.check(release, [], reject=True)
                    self.check(dict(release, draft=False), [self.tag], phase="public", reject=True)
        assets = self.release["assets"]
        for altered in (assets[:1], assets + assets[:1], [assets[0], assets[0]]):
            self.check(dict(self.release, assets=altered), [], reject=True)


class PreviewPublication(unittest.TestCase):
    """Repin the input on each change. No API, account or installed host is needed."""

    REQUIRED = ("TONE3000 starts on the CPU. We recommend keeping it on the CPU.\n\n"
                "A2 on the GPU is experimental and off by default. Its performance has not been fully tested or tuned. "
                "Audio can drop out on a busy computer.\n\n"
                "A2 on the GPU is available on M3 Ultra (Lite and Full) and M5 Max (Lite only), "
                "each on the macOS build it was measured on, at the buffer settings that passed for the selected delay. "
                "Everything else plays on the CPU. That includes A2 Full on M5 Max, "
                "where GPU results varied between tests.\n\n"
                "A2 on the GPU works only on Macs it was measured on. "
                "A macOS update turns it off until it is measured again.\n\n"
                "To try the GPU, use the GPU toggle on the main screen. Switch it off to return to the CPU.")
    DELAY = ("In Settings, open Experimental GPU to change GPU delay. Safer is the default. "
             "Lower gives the GPU less time to finish each block. "
             "If a change is pending, stop playback and check the status before continuing.")

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name).resolve()
        name = "TONE3000-0.0.5.pkg"
        package = b"stapled fixture"
        digest = hashlib.sha256(package).hexdigest()
        self.files = {35: package, 36: f"{digest}  {name}\n".encode()}
        self.record = dict(schema=installer.INSTALLER_SCHEMA, version="0.0.5", release_class="preview",
                           source="a" * 40, team="B" * 10, package_size=len(package), package_sha256=digest,
                           pace_verified=True, pace_verified_aax_sha256="1" * 64, copy_protected=False,
                           bundle_sha256_by_format={fmt: "1" * 64 for fmt in installer.BUNDLES.values()},
                           **installer.APPROVED_SDK_V005._asdict())
        self.inputs = SimpleNamespace(package=self.root / name)
        self.record["preview_records"] = preview_fixture(self, self.inputs, [])
        self.record["preview_manifest_sha256"] = self.inputs.preview_manifest_sha256
        self.tag = "v0.0.5-r1"
        self.host = {"sign_in": "not tested"}
        url = gate.API + "/releases"
        assets = [dict(id=i, url=f"{url}/assets/{i}", name=name + (".sha256" if i == 36 else ""),
                       size=len(data), state="uploaded", digest="sha256:" + hashlib.sha256(data).hexdigest())
                  for i, data in self.files.items()]
        self.release = dict(id=34, url=url + "/34", tag_name=self.tag, name="TONE3000 0.0.5 preview",
                            body=self.REQUIRED, target_commitish="a" * 40, draft=True, prerelease=False, assets=assets)

    def arguments(self):
        receipt, host = self.root / "receipt", self.root / "host"
        receipt.write_text(json.dumps(self.record))
        pin = hashlib.sha256(receipt.read_bytes()).hexdigest()
        host.write_text(json.dumps({"installer_sha256": pin, **self.host}))
        return ["--release-version", "0.0.5", "--release-class", "preview",
                "--phase", "draft" if self.release["draft"] else "public",
                "--receipt", str(receipt), "--receipt-sha256", pin, "--release-id", "34",
                "--package-id", "35", "--checksum-id", "36",
                "--preview-manifest", str(self.inputs.preview_manifest),
                "--preview-manifest-sha256", self.inputs.preview_manifest_sha256,
                "--host-receipt", str(host), "--host-receipt-sha256", hashlib.sha256(host.read_bytes()).hexdigest()]

    def publish(self, *, reject=False, argv=None):
        refs = [] if self.release["draft"] else [tag_row(self.tag)]
        actual_run = subprocess.run
        requested = []

        def run(cmd, **kwargs):
            if cmd[0] == "git":
                return actual_run(cmd, **kwargs)
            self.assertEqual(cmd[:2], ["ghread", "api"])
            self.assertEqual(cmd[3:], ["-H", "Accept: application/octet-stream"])
            self.assertTrue(kwargs["check"])
            asset = int(cmd[2].split("/")[-1])
            self.assertEqual(cmd[2], f"{gate.API}/releases/assets/{asset}")
            requested.append(asset)
            if self.files[asset] is None:
                raise subprocess.CalledProcessError(1, cmd)
            kwargs["stdout"].write(self.files[asset])

        out, err = io.StringIO(), io.StringIO()
        with patch.object(gate, "github", side_effect=[refs, self.release]), patch.object(subprocess, "run", run), \
                redirect_stdout(out), redirect_stderr(err):
            if reject:
                with self.assertRaises(SystemExit):
                    gate.main(self.arguments() if argv is None else argv)
                self.assertEqual(out.getvalue(), "")
                self.assertNotIn("PRIVATE", err.getvalue())
                return
            gate.main(self.arguments() if argv is None else argv)
        self.assertCountEqual(requested, [35, 36])
        result = json.loads(out.getvalue())
        self.assertEqual(result["release_class"], "preview")
        self.assertEqual(result["sign_in"], self.host["sign_in"])
        self.assertEqual(result["notes_sha256"], hashlib.sha256(self.release["body"].encode()).hexdigest())
        self.assertFalse(any(k.startswith(("live_", "a2_")) for k in result))

    def test_preview_draft_and_public(self):
        for draft in (True, False):
            self.release["draft"] = draft
            for sign_in in ("pass", "fail", "not tested"):
                self.host["sign_in"] = sign_in
                self.publish()
        self.release["body"] += "\n\n" + self.DELAY + "\n"
        self.publish()
        self.host["playback"] = {"Logic": "pass", "REAPER": "fail", "Pro Tools": "not tested", "Standalone": "pass"}
        self.publish(reject=True)
        self.release["body"] += ("\nPlayback with GPU off and on\n\n- Logic — pass\n- REAPER — fail\n"
                                 "- Pro Tools — not tested\n- Standalone — pass\n")
        self.publish()
        self.release["body"] = self.release["body"].replace("REAPER — fail", "REAPER — pass")
        self.publish(reject=True)

    def test_preview_requires_explicit_class_and_unmixed_inputs(self):
        argv = self.arguments()
        for bad in (argv[:2] + argv[4:], argv + ["--release-class=preview"], argv + ["--release-class=strict"],
                    argv + ["--live-collection", "PRIVATE"], argv + ["--a2-calibration-receipt", "PRIVATE"],
                    argv[:1] + ["0.0.4"] + argv[2:], argv[:-2], argv[:-1] + ["0" * 64]):
            self.publish(argv=bad, reject=True)
        for value in ("strict", None, "other"):
            self.record["release_class"] = value
            self.publish(reject=True)
        del self.record["release_class"]
        self.publish(reject=True)

    def test_preview_rejects_claims_and_unknown_receipt_fields(self):
        for key, value in (("a2_release_pair", ["Lite", "Full"]), ("qualified", True), ("timing_pass", True),
                           ("calibrated", True), ("notes", "PRIVATE"), ("release_version", "0.0.4"),
                           ("pace_verified", False), ("copy_protected", True), ("pace_verified_aax_sha256", "2" * 64),
                           ("preview_records", {}), ("preview_manifest_sha256", "1" * 64),
                           ("sdk", "1.321.0"), ("bundle_sha256_by_format", {"AAX": "1" * 64})):
            with self.subTest(key=key), patch.dict(self.record, {key: value}):
                self.publish(reject=True)

    def test_preview_requires_pinned_sign_in_metadata_only(self):
        for host in ({}, {"sign_in": "PRIVATE"}, {"sign_in": True}, {"sign_in": "pass", "qualified": True},
                     {"sign_in": "pass", "installer_sha256": "a" * 64}, {"sign_in": "fail", "playback": {}}):
            self.host = host
            self.publish(reject=True)

    def test_preview_duplicate_host_key_even_when_repinned(self):
        argv = self.arguments()
        path = self.root / "host"
        path.write_bytes(b'{"sign_in":"pass",' + path.read_bytes()[1:])
        argv[-1] = hashlib.sha256(path.read_bytes()).hexdigest()
        self.publish(argv=argv, reject=True)

    def test_preview_playback_enum_even_when_notes_agree(self):
        self.host["playback"] = {"Logic": "unknown", "REAPER": "pass", "Pro Tools": "fail", "Standalone": "pass"}
        self.release["body"] += ("\n\nPlayback with GPU off and on\n\n- Logic — unknown\n- REAPER — pass\n"
                                 "- Pro Tools — fail\n- Standalone — pass")
        self.publish(reject=True)

    def test_preview_download_length_independent_of_digest(self):
        originals = self.files.copy()
        for asset, original in originals.items():
            # Model a successful hash comparison even for a short download.
            with self.subTest(asset=asset), patch.dict(self.files, {asset: original[:-1]}), \
                    patch.object(installer, "stream_sha256",
                                 side_effect=[hashlib.sha256(data).hexdigest() for data in originals.values()]):
                self.publish(reject=True)

    def test_preview_notes_require_measured_tiers_build_and_buffer_limits(self):
        changes = (
            ("M3 Ultra (Lite and Full)", "M3 Ultra"),
            ("M5 Max (Lite only)", "M5 Max (Lite and Full)"),
            ("each on the macOS build it was measured on", "on every macOS build"),
            ("at the buffer settings that passed", "at any buffer size"),
            ("at the buffer settings that passed for the selected delay", "at any buffer size"),
            ("Everything else plays on the CPU.", ""),
            ("That includes A2 Full on M5 Max, where GPU results varied between tests.", ""),
            ("where GPU results varied between tests", "where GPU timing passed"),
        )
        for original, replacement in changes:
            with self.subTest(original=original):
                self.assertEqual(self.REQUIRED.count(original), 1)
                self.release["body"] = self.REQUIRED.replace(original, replacement)
                self.publish(reject=True)

    def test_preview_rejects_clean_omissions_with_and_without_delay_instructions(self):
        paragraph = self.REQUIRED.split("\n\n")[2]
        availability, fallback, explanation = paragraph.removesuffix(".").split(". ")
        omissions = (availability + ". ", fallback + ". ", " " + explanation + ".",
                     paragraph + "\n\n", " for the selected delay")
        for delay in (False, True):
            body = self.REQUIRED + ("\n\n" + self.DELAY if delay else "")
            for removed in omissions:
                with self.subTest(delay=delay, removed=removed):
                    self.assertEqual(body.count(removed), 1)
                    self.release["body"] = body.replace(removed, "")
                    self.publish(reject=True)

    def test_preview_no_unreviewed_public_claims(self):
        for bad in ("", None, self.REQUIRED.replace("experimental", "tested"), self.REQUIRED.replace("off", "on"),
                    self.REQUIRED.replace("only on Macs", "on all Macs"),
                    self.REQUIRED.replace("turns it off", "keeps it on"),
                    self.REQUIRED.replace("not been", "been"), self.REQUIRED.replace("can drop out", "works"),
                    self.REQUIRED.replace("recommend", "discourage"), self.REQUIRED + "\nCalibrated",
                    self.REQUIRED + "\nGPU qualified", self.REQUIRED + "\n**Timing** passed",
                    self.REQUIRED + "\n<!-- PRIVATE -->"):
            self.release["body"] = bad
            self.publish(reject=True)
        self.release.update(body=self.REQUIRED, name="Timing passed")
        self.publish(reject=True)

    def test_preview_rejects_unreviewed_asset_labels(self):
        self.release["assets"][0]["label"] = "Qualified"
        self.publish(reject=True)

    def test_preview_checks_both_downloads_despite_valid_metadata(self):
        for asset, original in self.files.copy().items():
            for changed in (None, original[:-1], original + b"x", b"x" + original[1:]):
                with self.subTest(asset=asset), patch.dict(self.files, {asset: changed}):
                    self.publish(reject=True)
        for field, value in (("digest", "sha256:" + "3" * 64), ("size", 1), ("state", "new")):
            with patch.dict(self.release["assets"][0], {field: value}):
                self.publish(reject=True)


class CpuPublication(unittest.TestCase):
    """A release with A2 on the CPU. It borrows the release fixture, not the GPU evidence."""

    def setUp(self):
        self.base = base = Publication()
        self.addCleanup(base.doCleanups)
        base.setUp()
        setting = patch.object(installer, "A2_ON_CPU", True)
        setting.start()
        self.addCleanup(setting.stop)
        self.record = {k: v for k, v in base.record.items() if not k.startswith("a2_")}
        self.record.update(a2_execution="cpu", bundle_sha256_by_format={
            **self.record["bundle_sha256_by_format"], "VST3": "2" * 64, "CLAP": "3" * 64, "AU": "4" * 64})
        self.report = {
            "mode": "a2-on-cpu", "check": "5" * 64, "model": gate.live_gate.A2_MODEL_SHA256, "passed": True, "unchanged": True,
            "bundle_problems": [], "status_problems": [],
            "bundles": {"/b/T.vst3": "2" * 64, "/b/T.clap": "3" * 64, "/b/T.component": "4" * 64},
            "runs": [{"key": f"{suffix}-{tier}-{rate}-{frames}-{count}", "passed": True, "problems": []}
                     for suffix in ("vst3", "clap", "component") for rate in (44100, 48000, 96000)
                     for frames in (32, 64, 128) for tier in ("lite", "full") for count in (1, 4)]}

    def publish(self, *, record=None, report=None, extra=(), drop=(), phase="draft", check="5" * 64, reject=None):
        base, path = self.base, self.base.root / "cpu report.json"
        path.write_text(json.dumps(self.report if report is None else report))
        base.receipt.write_text(json.dumps(self.record if record is None else record))
        options = {"--phase": phase, "--receipt": base.receipt,
                   "--receipt-sha256": hashlib.sha256(base.receipt.read_bytes()).hexdigest(),
                   "--a2-cpu-report": path, "--a2-cpu-report-sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
                   "--a2-cpu-check-sha256": check, "--live-collection": base.root / "live.json",
                   "--live-collection-sha256": base.collections["live"],
                   "--release-id": 34, "--package-id": 35, "--checksum-id": 36}
        argv = [str(item) for flag, value in options.items() if flag not in drop for item in (flag, value)]
        replies = [json.dumps([base.tag]), json.dumps(dict(base.release, draft=phase == "draft"))]
        with patch.object(subprocess, "check_output", side_effect=replies) as api, \
                redirect_stdout(io.StringIO()) as out, redirect_stderr(io.StringIO()):
            if reject is None:
                gate.main([*argv, *extra])
                return json.loads(out.getvalue())
            with self.assertRaisesRegex(SystemExit, reject):
                gate.main([*argv, *extra])
            self.assertEqual((api.call_count, out.getvalue()), (0, ""))

    def test_duplicate_cpu_key_is_never_printed(self):
        run = dict(self.report["runs"][0], key="private-canary")
        for phase in ("draft", "public"):
            self.publish(phase=phase, report=dict(self.report, runs=[run, run]),
                         reject="^FAIL: unexpected repeat in the A2 CPU sound report$")

    def test_a_passed_report_of_the_shipped_bundles_is_enough(self):
        for phase in ("draft", "public"):
            result = self.publish(phase=phase)
            self.assertEqual(result["a2_cpu_report_sha256"], hashlib.sha256(
                (self.base.root / "cpu report.json").read_bytes()).hexdigest())
            self.assertIsNone(result["a2_timing_manifest_sha256"])
        problem = "start: 1 late callbacks (longest took 809 us, latest began 85 us late)"
        late = dict(self.report["runs"][3], passed=False, problems=[problem], repeatable=True)
        self.publish(report=dict(self.report, runs=[late, late, *self.report["runs"]]))
        self.publish(report=dict(self.report, runs=[late] * 3 + self.report["runs"]), reject="unexpected repeat")
        # The recorded problems decide, not only the flag beside them.
        for problems in ([], ["start, instance 1: 0 callbacks like GPU sound and 1 with wrong sound"],
                         [problem, "start: 1 A2 GPU workers"], [problem + " and wrong sound"],
                         {problem: "wrong sound"}, [problem, 7], [[problem]], problem):
            with self.subTest(problems=problems):
                self.publish(report=dict(self.report, runs=[dict(late, problems=problems), *self.report["runs"]]),
                             reject="unexpected repeat")

    def test_each_cpu_input_is_required_and_pinned(self):
        for flag in ("--a2-cpu-report", "--a2-cpu-report-sha256", "--a2-cpu-check-sha256"):
            with self.subTest(flag=flag):
                self.publish(drop=(flag,), reject="2")
        self.publish(check="6" * 64, reject="another check")
        self.publish(check="0" * 64, reject="invalid a2_cpu_check_sha256")
        self.publish(drop=("--a2-cpu-report-sha256",), extra=("--a2-cpu-report-sha256", "7" * 64), reject="FAIL")
        self.base.live.side_effect = ValueError("incomplete release matrix")
        self.publish(reject="incomplete release matrix")

    def test_a_report_that_does_not_prove_the_shipped_sound_is_refused(self):
        runs, bundles = self.report["runs"], self.report["bundles"]
        failed = dict(runs[0], passed=False, problems=["wrong sound"], repeatable=False)
        unknown = {path.replace(".clap", ".lv2"): pin for path, pin in bundles.items()}
        for change, reason in (
                ({"mode": None}, "expected an A2 CPU"), ({"mode": "gpu"}, "expected an A2 CPU"),
                ({"model": "8" * 64}, "another model"), ({"model": None}, "another model"),
                ({"passed": False}, "did not pass"), ({"passed": 1}, "did not pass"), ({"unchanged": False}, "did not pass"),
                ({"bundle_problems": ["x"]}, "did not pass"), ({"status_problems": ["x"]}, "did not pass"),
                ({"runs": []}, "all 36 settings"), ({"runs": runs[1:]}, "all 36 settings"),
                ({"runs": [*runs, dict(runs[0], key="vst3-lite-48000-16-1")]}, "all 36 settings"),
                ({"runs": [failed, *runs[1:]]}, "all 36 settings"),
                ({"runs": [dict(runs[0], problems=["x"]), *runs[1:]]}, "all 36 settings"),
                ({"runs": [failed, *runs]}, "unexpected repeat"), ({"runs": [*runs, runs[0]]}, "unexpected repeat"),
                ({"bundles": {**bundles, "/b/T.vst3": "8" * 64}}, "another VST3"),
                ({"bundles": {**bundles, "/b/T.component": "8" * 64}}, "another AU"),
                ({"bundles": {k: v for k, v in bundles.items() if not k.endswith("clap")}}, "one VST3, one CLAP"),
                ({"bundles": {**bundles, "/c/T.vst3": "2" * 64}}, "one VST3, one CLAP"), ({"bundles": unknown}, "one VST3")):
            with self.subTest(change=change if len(str(change)) < 99 else reason):
                self.publish(report={**self.report, **change}, reject=reason)

    def test_cpu_and_gpu_evidence_do_not_mix(self):
        result = self.publish()
        self.base.live.assert_called_once_with(SimpleNamespace(**self.record), ["live"])
        self.assertEqual(result["live_collection_sha256"], self.base.collections["live"])
        for tier in ("lite", "full"):
            self.assertNotIn(f"a2_{tier}_collection_sha256", result)
            self.publish(extra=(f"--a2-{tier}-collection", "unused"), reject="2")
        for change in ({"a2_execution": None}, {"a2_execution": "gpu"}, {"a2_release_pair": ["a", "b"]},
                       {"a2_timing_manifest_sha256": "a" * 64}, {"a2_gpu_audio": True}, {"a2_gpu_audio": None}):
            with self.subTest(change=change):
                self.publish(record={**self.record, **change}, reject="receipt for A2 on the CPU")
        self.publish(record=self.base.record, reject="receipt for A2 on the CPU")
        self.publish(extra=("--a2-timing-manifest-sha256", "a" * 64), reject="2")

    def test_a_cpu_report_cannot_stand_in_for_a2_on_the_gpu(self):
        gpu = self.base.arguments("draft", self.base.args.a2_calibration_receipt_sha256,
                                  self.base.args.a2_timing_manifest_sha256)
        with patch.object(installer, "A2_ON_CPU", False), redirect_stdout(io.StringIO()), \
                self.assertRaisesRegex(SystemExit, "cannot stand in"):
            gate.main([*gpu, "--a2-cpu-check-sha256", "5" * 64])

    def test_a_receipt_for_a2_on_the_cpu_cannot_publish_a_gpu_release(self):
        self.base.receipt.write_text(json.dumps(dict(self.base.record, a2_execution="cpu")))
        self.base.pin = hashlib.sha256(self.base.receipt.read_bytes()).hexdigest()
        gpu = self.base.arguments("draft", self.base.args.a2_calibration_receipt_sha256,
                                  self.base.args.a2_timing_manifest_sha256)
        with patch.object(installer, "A2_ON_CPU", False), redirect_stdout(io.StringIO()), \
                self.assertRaisesRegex(SystemExit, "for A2 on the CPU"):
            gate.main(gpu)


if __name__ == "__main__":
    unittest.main()
