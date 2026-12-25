#!/usr/bin/env python3
"""Prepare a receipt manifest for manual live DAW verification.

This tool only inventories installed hosts and records the test matrix. It does
not launch a DAW, load a plug-in, or claim that any host test passed.
"""
from __future__ import annotations
import argparse, json, plistlib, subprocess
from datetime import datetime, timezone
from pathlib import Path

HOSTS = {
    "logic": Path("/Applications/Logic Pro.app"),
    "reaper": Path("/Applications/REAPER.app"),
    "pro_tools": Path("/Applications/Pro Tools.app"),
}
RATES = (44100, 48000, 96000)


def bundle_version(app: Path) -> dict:
    info = app / "Contents/Info.plist"
    if not info.exists():
        return {"present": False}
    with info.open("rb") as fh:
        plist = plistlib.load(fh)
    return {
        "present": True,
        "path": str(app),
        "bundle_id": plist.get("CFBundleIdentifier"),
        "version": plist.get("CFBundleShortVersionString"),
        "build": plist.get("CFBundleVersion"),
    }


def sha256(path: Path) -> str | None:
    if not path.is_file():
        return None
    result = subprocess.run(["shasum", "-a", "256", str(path)], capture_output=True, text=True, check=True)
    return result.stdout.split()[0]


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--plugin", type=Path, required=True, help="exact shipped plug-in bundle")
    parser.add_argument("--fixture", type=Path, required=True, help="pinned stereo WAV fixture")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    manifest = {
        "created_utc": datetime.now(timezone.utc).isoformat(),
        "status": "prepared_only",
        "claims": {"live_host_verification": False, "realtime_a2": False},
        "hosts": {name: bundle_version(path) for name, path in HOSTS.items()},
        "plugin": {"path": str(args.plugin), "exists": args.plugin.exists(), "sha256": sha256(args.plugin)},
        "fixture": {"path": str(args.fixture), "exists": args.fixture.exists(), "sha256": sha256(args.fixture)},
        "matrix": {
            "sample_rates_hz": list(RATES),
            "instances": [1, 4],
            "formats": ["AU", "VST3", "AAX"],
            "required_receipts": [
                "host_version_and_build", "plugin_bundle_sha256", "sample_rate", "block_size",
                "instance_count", "catalog_auth_persisted", "GPU_or_CPU_path", "rendered_output_sha256",
                "no_dialog_or_error", "editor_open_and_close", "fresh_host_restart",
            ],
        },
    }
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(manifest, indent=2) + "\n")
    print(json.dumps(manifest, indent=2))
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
