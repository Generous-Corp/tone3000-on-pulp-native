"""Synthetic exact-release checks. No GitHub writes or publication evidence."""
from contextlib import redirect_stdout
from copy import deepcopy
import hashlib
import io
import json
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

import validate_v004 as installer
import verify_v004_publication as gate


def tag_row(name="v0.0.4", kind="commit", sha="a" * 40):
    api = "https://api.github.com/repos/Generous-Corp/tone3000-on-pulp-native/git"
    return {"ref": f"refs/tags/{name}", "node_id": f"REF_{name}", "url": f"{api}/refs/tags/{name}",
            "object": {"type": kind, "sha": sha, "url": f"{api}/{kind}s/{sha}"}}


class Publication(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.receipt = Path(work.name) / "approved.json"
        self.record = {
            "schema": "tone3000.installer-validation.v2", "version": "0.0.4", "team": "D" * 10,
            "pace_verified_aax_sha256": "1" * 64, "a2_calibration_receipt_sha256": "2" * 64,
            "a2_timing_manifest_sha256": "4" * 64,
            "a2_release_pair": ["Mac123,4-25A100a-lite.json", "Mac123,4-25A100a-full.json"],
            "package_sha256": "f" * 64, "package_size": 23456, "source": "a" * 40, "pulp": "b" * 40,
            "sdk": "9.9.9", "sdk_archive_sha256": "c" * 64, "vellum_version": "0.2.13",
            "vellum_archive_sha256": "d" * 64,
        }
        pin = installer.ReleaseSDK("9.9.9", "b" * 40, "c" * 64, "0.2.13", "d" * 64)
        approval = patch.object(installer, "APPROVED_SDK", pin)
        approval.start()
        self.addCleanup(approval.stop)
        self.receipt.write_text(json.dumps(self.record))
        self.pin = hashlib.sha256(self.receipt.read_bytes()).hexdigest()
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

    def check(self, release, refs, phase="draft", reject=False, calibration="2" * 64, timing="4" * 64):
        argv = ["--phase", phase, "--receipt", str(self.receipt), "--receipt-sha256", self.pin,
                "--a2-calibration-receipt-sha256", calibration, "--a2-timing-manifest-sha256", timing,
                "--release-id", "34", "--package-id", "35", "--checksum-id", "36"]
        replies = [json.dumps(refs), json.dumps(release)]
        with patch.object(subprocess, "check_output", side_effect=replies) as api, redirect_stdout(io.StringIO()) as out:
            if reject:
                with self.assertRaisesRegex(SystemExit, "FAIL:"):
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
        self.assertEqual({item[0] for item in result["assets"].values()}, {35, 36})

    def test_stale_or_ineligible_pair_stops_before_github(self):
        lite, full = self.record["a2_release_pair"]
        for pair in (None, [lite], [full, full], [lite, "Mac123,4-25A101-full.json"],
                     [lite, "Mac9,6-25A100a-full.json"], ["bad-lite.json", "bad-full.json"],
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
        for digest in ("", "0" * 64, "A" * 64, "2" * 63, "3" * 64, True, None):
            record = dict(self.record, a2_calibration_receipt_sha256=digest)
            self.receipt.write_text(json.dumps(record))
            self.pin = hashlib.sha256(self.receipt.read_bytes()).hexdigest()
            for phase in ("draft", "public"):
                for expected in (["2" * 64, digest] if isinstance(digest, str) and digest != "3" * 64
                                 else ["2" * 64]):
                    with self.subTest(digest=digest, phase=phase, expected=expected):
                        self.assertEqual(self.check(dict(self.release, draft=phase == "draft"),
                                                    [self.tag], phase, True, expected), 0)

    def test_missing_invalid_or_different_timing_pin_stops_before_github(self):
        for digest in ("", "0" * 64, "A" * 64, "4" * 63, "3" * 64, True, None):
            record = dict(self.record, a2_timing_manifest_sha256=digest)
            if digest is None:
                del record["a2_timing_manifest_sha256"]
            self.receipt.write_text(json.dumps(record))
            self.pin = hashlib.sha256(self.receipt.read_bytes()).hexdigest()
            for phase in ("draft", "public"):
                for pin in (["4" * 64, digest] if isinstance(digest, str) and digest != "3" * 64
                            else ["4" * 64]):
                    with self.subTest(digest=digest, phase=phase, pin=pin):
                        self.assertEqual(self.check(dict(self.release, draft=phase == "draft"),
                                                    [self.tag], phase, reject=True, timing=pin), 0)

    def test_pinned_rehearsal_sdk_cannot_qualify_by_adding_a_digest(self):
        rehearsal = installer.ReleaseSDK("1.319.0", "b" * 40, "c" * 64, "0.2.13", "d" * 64)
        self.receipt.write_text(json.dumps(dict(self.record, sdk="1.319.0")))
        self.pin = hashlib.sha256(self.receipt.read_bytes()).hexdigest()
        with patch.object(installer, "APPROVED_SDK", rehearsal):
            for phase in ("draft", "public"):
                with self.subTest(phase=phase):
                    self.assertEqual(self.check(dict(self.release, draft=phase == "draft"),
                                                [self.tag], phase, True), 0)

    def test_legacy_or_unverified_aax_stops_before_github(self):
        for invalid in ({"schema": "tone3000.installer-validation.v1"},
                        {"schema": "tone3000.installer-inspection.v1"},
                        {"pace_verified_aax_sha256": None}, {"pace_verified_aax_sha256": True},
                        {"pace_verified_aax_sha256": "0" * 64}, {"pace_verified_aax_sha256": "abc"}):
            record = {**self.record, **invalid}
            if invalid.get("pace_verified_aax_sha256", "") is None:
                record.pop("pace_verified_aax_sha256", None)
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


if __name__ == "__main__":
    unittest.main()
