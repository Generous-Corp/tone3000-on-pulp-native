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

import verify_v004_publication as gate


class Publication(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.receipt = Path(work.name) / "approved.json"
        self.record = {
            "schema": "tone3000.installer-validation.v1", "version": "0.0.4", "team": "D" * 10,
            "package_sha256": "f" * 64, "package_size": 23456, "source": "a" * 40, "pulp": "b" * 40,
            "sdk": "9.9.9", "sdk_archive_sha256": "c" * 64, "vellum_version": "0.2.13",
            "vellum_archive_sha256": "d" * 64,
        }
        self.receipt.write_text(json.dumps(self.record))
        self.pin = hashlib.sha256(self.receipt.read_bytes()).hexdigest()
        self.tag = {"ref": "refs/tags/v0.0.4", "object": {"type": "commit", "sha": "a" * 40}}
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

    def check(self, release, refs, phase="draft", reject=False):
        argv = ["--phase", phase, "--receipt", str(self.receipt), "--receipt-sha256", self.pin,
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
        self.assertEqual({item[0] for item in result["assets"].values()}, {35, 36})

    def test_exact_draft_and_public_identities(self):
        self.check(self.release, [])
        self.check(self.release, [self.tag])
        public = dict(self.release, draft=False)
        self.check(public, [self.tag], phase="public")
        self.check(public, [], phase="public", reject=True)
        self.check(self.release, [dict(self.tag, object={"type": "commit", "sha": "0" * 40})], reject=True)
        self.check(self.release, [self.tag, self.tag], reject=True)

    def test_otherwise_valid_receipt_change_rejected_before_api_access(self):
        self.receipt.write_text(json.dumps(dict(self.record, team="E" * 10)))
        self.assertEqual(self.check(self.release, [], reject=True), 0)

    def test_even_repinned_held_sdk_rejected_before_api_access(self):
        self.receipt.write_text(json.dumps(dict(self.record, sdk="1.314.0")))
        self.pin = hashlib.sha256(self.receipt.read_bytes()).hexdigest()
        self.assertEqual(self.check(self.release, [], reject=True), 0)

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
