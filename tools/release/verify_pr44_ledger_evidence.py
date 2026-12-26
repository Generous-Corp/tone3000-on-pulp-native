#!/usr/bin/env python3
"""Verify the external PR44 receipts against a checked-in manifest.

The recovery evidence root is supplied by the operator. No files are copied into
this repository and no result is promoted to a release claim by this helper.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
from typing import Any

EXPECTED_REVIEW_TARGET_HEAD = "60c1ff9e453b08da2dd8ad39fa1cade895145eed"
EXPECTED_EVIDENCE_SCOPE = "historical_receipts_only"
EXPECTED_ARTIFACTS = {
    "astra-ledger-60c1ff9/review.md": {
        "kind": "astra_review",
        "size": 591,
        "sha256": "ab94dd82515ff3814ab047798f0e562c38b125d5c798d1cf92ebf2ead59b764a",
        "source_provenance": "reviewed_head:60c1ff9e453b08da2dd8ad39fa1cade895145eed",
    },
    "astra-pr44-60c1ff9/review.md": {
        "kind": "astra_review",
        "size": 3640,
        "sha256": "784fcc89cecb450fd4042cb4e0e0fb92b1e43b359823eeb24c56434d30045e59",
        "source_provenance": "reviewed_head:60c1ff9e453b08da2dd8ad39fa1cade895145eed",
    },
    "ledger-pr44-repair-tests-1351.log": {
        "kind": "validator",
        "size": 532,
        "sha256": "e815e99d95447156b11aade85bafe442d7d4ba3e4db45086a97f1880d6af28cd",
        "source_provenance": "source_revision:unverified",
    },
    "ledger-pr44-repair2-tests-1402.log": {
        "kind": "validator",
        "size": 532,
        "sha256": "b4bec73d27a698991cc3296f4c91b66a7c196e6920348d6333ff13ec1781108e",
        "source_provenance": "source_revision:unverified",
    },
}


def validate_manifest_structure(manifest: dict[str, Any]) -> None:
    if manifest.get("schema") != "tone3000.pr44.ledger-evidence.v1":
        raise ValueError("unexpected manifest schema")
    if manifest.get("evidence_scope") != EXPECTED_EVIDENCE_SCOPE:
        raise ValueError(
            "manifest evidence_scope must be historical_receipts_only; "
            "it cannot be used as current-head evidence"
        )
    if manifest.get("review_target_head") != EXPECTED_REVIEW_TARGET_HEAD:
        raise ValueError("review_target_head does not match the reviewed source head")
    artifacts = manifest.get("artifacts")
    if not isinstance(artifacts, list) or len(artifacts) != len(EXPECTED_ARTIFACTS):
        raise ValueError("manifest must contain exactly four receipt entries")
    paths = [item.get("relative_path") for item in artifacts if isinstance(item, dict)]
    if len(paths) != len(set(paths)):
        raise ValueError("manifest contains duplicate receipt paths")
    if set(paths) != set(EXPECTED_ARTIFACTS):
        raise ValueError("manifest receipt set is incomplete or unexpected")
    for item in artifacts:
        if not isinstance(item, dict):
            raise ValueError("manifest receipt entry is not an object")
        relative = item.get("relative_path")
        if not isinstance(relative, str):
            raise ValueError("manifest receipt path is not a string")
        path = Path(relative)
        if path.is_absolute() or ".." in path.parts:
            raise ValueError(f"unsafe relative path: {relative}")
        expected = EXPECTED_ARTIFACTS[relative]
        for field in ("kind", "size", "sha256", "source_provenance"):
            if item.get(field) != expected[field]:
                raise ValueError(f"unexpected {field} for {relative}")
    kinds = [item["kind"] for item in artifacts]
    if kinds.count("astra_review") != 2 or kinds.count("validator") != 2:
        raise ValueError("manifest must contain two Astra reviews and two validator receipts")


def _resolve_receipt(root: Path, relative: Path) -> Path:
    """Resolve a receipt and require a regular file below the evidence root."""
    root = root.resolve(strict=True)
    if not root.is_dir():
        raise ValueError(f"evidence root is not a directory: {root}")
    candidate = root / relative
    if candidate.is_symlink():
        raise ValueError(f"receipt must be a regular file, not a symlink: {relative}")
    resolved = candidate.resolve(strict=True)
    if resolved == root or root not in resolved.parents:
        raise ValueError(f"receipt resolves outside evidence root: {relative}")
    if not resolved.is_file():
        raise ValueError(f"receipt is not a regular file: {relative}")
    return resolved


def verify_manifest(root: Path, manifest: dict[str, Any]) -> list[str]:
    validate_manifest_structure(manifest)
    root = root.resolve()
    output: list[str] = []
    for item in manifest["artifacts"]:
        relative = Path(item["relative_path"])
        path = _resolve_receipt(root, relative)
        data = path.read_bytes()
        digest = hashlib.sha256(data).hexdigest()
        size = len(data)
        if size != item["size"] or digest != item["sha256"]:
            raise ValueError(
                f"MISMATCH {relative}: size={size} sha256={digest} "
                f"expected_size={item['size']} expected_sha256={item['sha256']}"
            )
        output.append(f"PASS {relative} {size} bytes sha256={digest}")
    return output


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", type=Path, required=True, help="recovery evidence root")
    parser.add_argument(
        "--manifest",
        type=Path,
        default=Path(__file__).parents[2] / "docs/release-evidence/pr44-ledger-evidence.json",
    )
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text())
    for line in verify_manifest(args.root, manifest):
        print(line)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
