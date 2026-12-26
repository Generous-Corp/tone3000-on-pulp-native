"""Structural tests for the PR44 evidence manifest checker."""
from __future__ import annotations

import json
import unittest
from hashlib import sha256
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import patch

import verify_pr44_ledger_evidence as verifier


ROOT = Path(__file__).parents[2]
MANIFEST_PATH = ROOT / "docs/release-evidence/pr44-ledger-evidence.json"


class ManifestStructureTests(unittest.TestCase):
    def setUp(self) -> None:
        self.manifest = json.loads(MANIFEST_PATH.read_text())

    def test_checked_in_manifest_is_complete(self):
        verifier.validate_manifest_structure(self.manifest)

    def test_rejects_empty_artifact_list(self):
        self.manifest["artifacts"] = []
        with self.assertRaisesRegex(ValueError, "exactly four"):
            verifier.validate_manifest_structure(self.manifest)

    def test_rejects_missing_receipt(self):
        self.manifest["artifacts"] = self.manifest["artifacts"][:-1]
        with self.assertRaisesRegex(ValueError, "exactly four"):
            verifier.validate_manifest_structure(self.manifest)

    def test_rejects_duplicate_receipt(self):
        self.manifest["artifacts"][3]["relative_path"] = self.manifest["artifacts"][2]["relative_path"]
        with self.assertRaisesRegex(ValueError, "duplicate"):
            verifier.validate_manifest_structure(self.manifest)

    def test_rejects_wrong_source_head(self):
        self.manifest["review_target_head"] = "0" * 40
        with self.assertRaisesRegex(ValueError, "review_target_head"):
            verifier.validate_manifest_structure(self.manifest)

    def test_checked_in_manifest_is_historical_only(self):
        self.assertEqual(self.manifest["evidence_scope"], "historical_receipts_only")

    def test_rejects_current_head_evidence_scope(self):
        self.manifest["evidence_scope"] = "current_head"
        with self.assertRaisesRegex(ValueError, "historical_receipts_only"):
            verifier.validate_manifest_structure(self.manifest)

    def test_rejects_receipt_symlink(self):
        with TemporaryDirectory() as temporary:
            root = Path(temporary)
            outside = root.parent / f"{root.name}-outside"
            outside.write_text("outside")
            try:
                (root / "receipt.log").symlink_to(outside)
                with self.assertRaisesRegex(ValueError, "symlink"):
                    verifier._resolve_receipt(root, Path("receipt.log"))
            finally:
                outside.unlink(missing_ok=True)

    def _fixture_manifest(self, root: Path) -> tuple[dict, dict]:
        artifacts = []
        expected = {}
        for index, (relative, kind) in enumerate(
            (
                ("astra-one/review.md", "astra_review"),
                ("astra-two/review.md", "astra_review"),
                ("validator-one.log", "validator"),
                ("validator-two.log", "validator"),
            )
        ):
            data = f"fixture receipt {index}\n".encode()
            path = root / relative
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
            metadata = {
                "kind": kind,
                "size": len(data),
                "sha256": sha256(data).hexdigest(),
                "source_provenance": "source_revision:fixture",
            }
            expected[relative] = metadata
            artifacts.append({"relative_path": relative, **metadata})
        return (
            {
                "schema": "tone3000.pr44.ledger-evidence.v1",
                "evidence_scope": "historical_receipts_only",
                "review_target_head": "fixture-head",
                "artifacts": artifacts,
            },
            expected,
        )

    def test_verifies_complete_fixture_receipts(self):
        with TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest, expected = self._fixture_manifest(root)
            with patch.object(verifier, "EXPECTED_ARTIFACTS", expected), patch.object(
                verifier, "EXPECTED_REVIEW_TARGET_HEAD", "fixture-head"
            ):
                output = verifier.verify_manifest(root, manifest)
            self.assertEqual(len(output), 4)
            self.assertTrue(all(line.startswith("PASS ") for line in output))

    def test_rejects_fixture_digest_mismatch(self):
        with TemporaryDirectory() as temporary:
            root = Path(temporary)
            manifest, expected = self._fixture_manifest(root)
            receipt = root / manifest["artifacts"][0]["relative_path"]
            original = receipt.read_bytes()
            receipt.write_bytes(bytes([original[0] ^ 1]) + original[1:])
            with patch.object(verifier, "EXPECTED_ARTIFACTS", expected), patch.object(
                verifier, "EXPECTED_REVIEW_TARGET_HEAD", "fixture-head"
            ):
                with self.assertRaisesRegex(ValueError, "MISMATCH"):
                    verifier.verify_manifest(root, manifest)


if __name__ == "__main__":
    unittest.main()
