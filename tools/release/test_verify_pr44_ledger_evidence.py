"""Structural tests for the PR44 evidence manifest checker."""
from __future__ import annotations

import json
import unittest
from pathlib import Path

from verify_pr44_ledger_evidence import validate_manifest_structure


ROOT = Path(__file__).parents[2]
MANIFEST_PATH = ROOT / "docs/release-evidence/pr44-ledger-evidence.json"


class ManifestStructureTests(unittest.TestCase):
    def setUp(self) -> None:
        self.manifest = json.loads(MANIFEST_PATH.read_text())

    def test_checked_in_manifest_is_complete(self):
        validate_manifest_structure(self.manifest)

    def test_rejects_empty_artifact_list(self):
        self.manifest["artifacts"] = []
        with self.assertRaisesRegex(ValueError, "exactly four"):
            validate_manifest_structure(self.manifest)

    def test_rejects_missing_receipt(self):
        self.manifest["artifacts"] = self.manifest["artifacts"][:-1]
        with self.assertRaisesRegex(ValueError, "exactly four"):
            validate_manifest_structure(self.manifest)

    def test_rejects_duplicate_receipt(self):
        self.manifest["artifacts"][3]["relative_path"] = self.manifest["artifacts"][2]["relative_path"]
        with self.assertRaisesRegex(ValueError, "duplicate"):
            validate_manifest_structure(self.manifest)

    def test_rejects_wrong_source_head(self):
        self.manifest["receipt_source_head"] = "0" * 40
        with self.assertRaisesRegex(ValueError, "source head"):
            validate_manifest_structure(self.manifest)


if __name__ == "__main__":
    unittest.main()
