#!/usr/bin/env python3
"""Prepare a receipt manifest for manual live DAW verification.

This tool only inventories installed hosts and records the test matrix. It does
not launch a DAW, load a plug-in, or claim that any host test passed.
"""
from __future__ import annotations
import argparse, hashlib, json, plistlib, subprocess, wave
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
    if not path.exists():
        return None
    digest = hashlib.sha256()
    if path.is_file():
        digest.update(path.read_bytes())
    else:
        files = sorted(item for item in path.rglob("*") if item.is_file())
        for item in files:
            digest.update(item.relative_to(path).as_posix().encode())
            digest.update(b"\0")
            digest.update(item.read_bytes())
    return digest.hexdigest()


def codesign_identity(path: Path) -> str | None:
    if not path.exists():
        return None
    try:
        result = subprocess.run(
            ["codesign", "-dvv", str(path)],
            capture_output=True,
            text=True,
            check=False,
        )
    except OSError:
        return None
    for line in (result.stderr + "\n" + result.stdout).splitlines():
        if line.startswith("Authority="):
            return line.split("=", 1)[1]
    return None


def validate_fixture(path: Path) -> dict:
    if not path.is_file():
        return {"present": False}
    try:
        with wave.open(str(path), "rb") as audio:
            channels, rate, frames = audio.getnchannels(), audio.getframerate(), audio.getnframes()
    except (EOFError, OSError, wave.Error) as error:
        return {"present": True, "readable": False, "error": str(error)}
    return {"present": True, "channels": channels, "sample_rate_hz": rate, "frames": frames,
            "readable": True, "valid_pinned_stereo_48k": channels == 2 and rate == 48000 and frames > 0}


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--plugin", type=Path, required=True, help="exact shipped plug-in bundle")
    parser.add_argument("--fixture", type=Path, required=True, help="pinned stereo WAV fixture")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--source-commit", default=None)
    parser.add_argument("--pulp-version", default=None)
    parser.add_argument("--vellum-version", default=None)
    parser.add_argument("--logic-path", type=Path, default=HOSTS["logic"])
    parser.add_argument("--reaper-path", type=Path, default=HOSTS["reaper"])
    parser.add_argument("--pro-tools-path", type=Path, default=HOSTS["pro_tools"])
    args = parser.parse_args()
    manifest = {
        "created_utc": datetime.now(timezone.utc).isoformat(),
        "status": "prepared_only",
        "claims": {"live_host_verification": False, "realtime_a2": False},
        "hosts": {"logic": bundle_version(args.logic_path), "reaper": bundle_version(args.reaper_path),
                  "pro_tools": bundle_version(args.pro_tools_path)},
        "plugin": {"path": str(args.plugin), "exists": args.plugin.exists(), "sha256": sha256(args.plugin)},
        "fixture": {"path": str(args.fixture), "sha256": sha256(args.fixture), **validate_fixture(args.fixture)},
        "provenance": {"source_commit": args.source_commit, "pulp_version": args.pulp_version,
                        "vellum_version": args.vellum_version,
                        "codesign_identity": codesign_identity(args.plugin)},
        "matrix": {
            "sample_rates_hz": list(RATES),
            "instances": [1, 4],
            "host_formats": [{"host": "logic", "format": "AU", "rates_hz": list(RATES)},
                             {"host": "reaper", "format": "VST3", "rates_hz": list(RATES)},
                             {"host": "pro_tools", "format": "AAX", "rates_hz": list(RATES)}],
            "block_sizes": [32, 64, 128],
            "required_receipts": [
                "host_version_and_build", "plugin_bundle_sha256", "sample_rate", "block_size",
                "instance_count", "catalog_auth_persisted", "GPU_or_CPU_path", "rendered_output_sha256",
                "gpu_status_message", "cpu_fallback_result", "impulse_latency_frames",
                "full_tail_completed", "state_restore_after_restart", "no_dialog_or_error",
                "editor_open_and_close", "fresh_host_restart",
            ],
        },
    }
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(manifest, indent=2) + "\n")
    print(json.dumps(manifest, indent=2))
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
