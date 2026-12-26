#!/usr/bin/env python3
"""Verify external PR44 receipts against a checked-in manifest.

The recovery evidence root is supplied by the operator. No files are copied into
this repository and no result is promoted to a release claim by this helper.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path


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
    if manifest.get("schema") != "tone3000.pr44.ledger-evidence.v1":
        raise SystemExit("unexpected manifest schema")
    for item in manifest["artifacts"]:
        relative = Path(item["relative_path"])
        if relative.is_absolute() or ".." in relative.parts:
            raise SystemExit(f"unsafe relative path: {relative}")
        path = args.root / relative
        data = path.read_bytes()
        digest = hashlib.sha256(data).hexdigest()
        size = len(data)
        if size != item["size"] or digest != item["sha256"]:
            raise SystemExit(
                f"MISMATCH {relative}: size={size} sha256={digest} "
                f"expected_size={item['size']} expected_sha256={item['sha256']}"
            )
        print(f"PASS {relative} {size} bytes sha256={digest}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
