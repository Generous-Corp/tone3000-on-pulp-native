#!/usr/bin/env python3
"""Prepare a fail-closed 15-minute live-host verification checklist.

This command inventories a shipped bundle, the pinned WAV fixture, and the
installed Logic, REAPER, and Pro Tools identities. It never launches a host,
loads a plug-in, signs in, captures audio, or marks a live receipt verified.
The output is a preflight plan that an operator must complete with the existing
live receipt verifier after observing each host.
"""
from __future__ import annotations

import argparse
from datetime import datetime, timezone
import importlib.util
import json
from pathlib import Path
import sys
from types import SimpleNamespace


ROOT = Path(__file__).resolve().parents[2]
PREPARE_PATH = ROOT / "native" / "tools" / "prepare-live-host-verification.py"
SPEC = importlib.util.spec_from_file_location("prepare_live_host_verification", PREPARE_PATH)
if SPEC is None or SPEC.loader is None:  # pragma: no cover - installation failure
    raise RuntimeError(f"could not load {PREPARE_PATH}")
prepare = importlib.util.module_from_spec(SPEC)
sys.path.insert(0, str(PREPARE_PATH.parent))
try:
    SPEC.loader.exec_module(prepare)
finally:
    sys.path.pop(0)

FORMATS = ("Standalone", "AU", "VST3", "CLAP", "AAX")
HOST_NAMES = ("logic", "reaper", "pro_tools")
MANUAL_CHECKLIST = (
    ("identity", "Confirm the preflight bundle path, bundle hash, loaded module path and module hash match the installed payload."),
    ("host", "Record the exact host bundle identifier, version and build for the current host."),
    ("signed_out", "Start signed out and capture the catalog sign-in state without recording account data or tokens."),
    ("sign_in", "Complete sign-in with the operator-owned account and record only the successful observation."),
    ("catalog_load", "Load one catalog tone and record the model change and load result."),
    ("audio_one", "Render one instance at 44.1, 48 and 96 kHz at 32, 64 and 128 frames, recording output and path."),
    ("audio_four", "Render four independent instances at the same rates and buffers, recording membership, order and output."),
    ("deadline", "Record callback deadline and fallback results, including explicit eligibility and reason."),
    ("editor", "Open, close and reopen the editor, keeping editor evidence separate from audio evidence."),
    ("restart", "Quit and reopen the host, then verify session persistence and state restore."),
    ("logout", "Explicitly sign out, restart the host once, and record the signed-out result."),
    ("receipt", "Write one receipt with every required field, exact timestamp, fixture hash and loaded-module identity."),
)


def parser() -> argparse.ArgumentParser:
    result = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    result.add_argument("--plugin", type=Path, required=True, help="exact shipped app or plug-in bundle")
    result.add_argument("--fixture", type=Path, required=True, help="pinned stereo WAV fixture")
    result.add_argument("--source-commit", required=True, type=prepare.exact_commit)
    result.add_argument("--pulp-version", required=True, type=prepare.release_version)
    result.add_argument("--pulp-source-commit", required=True, type=prepare.exact_commit)
    result.add_argument("--pulp-sdk-archive-sha256", required=True, type=prepare.exact_sha256)
    result.add_argument("--vellum-version", required=True, type=prepare.release_version)
    result.add_argument("--vellum-archive-sha256", required=True, type=prepare.exact_sha256)
    result.add_argument("--logic-path", type=Path, default=prepare.HOSTS["logic"])
    result.add_argument("--reaper-path", type=Path, default=prepare.HOSTS["reaper"])
    result.add_argument("--pro-tools-path", type=Path, default=prepare.HOSTS["pro_tools"])
    result.add_argument("--output", type=Path, help="optional new JSON report path")
    return result


def _fingerprints(args):
    selection = prepare.HOST_FORMATS.get(args.plugin.suffix.lower())
    if not selection or args.plugin.is_symlink() or not args.plugin.is_dir():
        raise ValueError("--plugin must be a Standalone, AU, VST3, CLAP or AAX directory bundle")
    if args.fixture.is_symlink() or not args.fixture.is_file():
        raise ValueError("--fixture must be a regular non-symlink WAV file")
    plugin_key = prepare.path_key(args.plugin)
    plugin_sha = prepare.sha256(args.plugin, bundle_key=plugin_key)
    fixture_sha = prepare.fixture_fingerprint(args.fixture)
    return selection[1], {
        "--plugin": (args.plugin, plugin_key, plugin_sha),
        "--fixture": (args.fixture, prepare.path_key(args.fixture), fixture_sha),
    }


def _inventory_args(args):
    return SimpleNamespace(
        plugin=args.plugin, fixture=args.fixture,
        source_commit=args.source_commit, pulp_version=args.pulp_version,
        pulp_source_commit=args.pulp_source_commit,
        pulp_sdk_archive_sha256=args.pulp_sdk_archive_sha256,
        vellum_version=args.vellum_version,
        vellum_archive_sha256=args.vellum_archive_sha256,
        logic_path=args.logic_path, reaper_path=args.reaper_path,
        pro_tools_path=args.pro_tools_path,
    )


def build_preflight(args, now=None):
    fmt, fingerprints = _fingerprints(args)
    manifest = prepare.inventory(_inventory_args(args), fmt, fingerprints)
    hosts = manifest["hosts"]
    blockers = []
    for host in HOST_NAMES:
        identity = hosts[host]
        if not identity.get("present") or identity.get("error"):
            blockers.append(f"{host} host is not an installed readable bundle")
        if not all(identity.get(key) for key in ("bundle_id", "version", "build")):
            blockers.append(f"{host} host identity is incomplete")
    authority = manifest["provenance"].get("codesign_identity")
    if not authority:
        blockers.append("plugin has no readable Developer ID signing authority")
    fixture = manifest["fixture"]
    if not fixture.get("valid_pinned_stereo_48k"):
        blockers.append("fixture is not the pinned readable stereo 48 kHz WAV")
    report = {
        "schema": "tone3000.live-host-preflight.v1",
        "status": "blocked" if blockers else "ready_for_manual_observation",
        "claims": {"live_host_verification": False, "realtime_a2": False},
        "manual_observations_required": True,
        "limitations": [
            "This report inventories inputs only. It does not launch a host, load a plug-in, sign in, render audio, inspect an editor, or verify realtime behavior.",
            "A successful preflight is not a live-host receipt and cannot establish A2 realtime support.",
            "Run the existing live receipt verifier after the operator records every required observation.",
        ],
        "preflight_timestamp_utc": now or datetime.now(timezone.utc).isoformat().replace("+00:00", "Z"),
        "plugin": manifest["plugin"],
        "fixture": fixture,
        "hosts": hosts,
        "provenance": manifest["provenance"],
        "matrix": manifest["matrix"],
        "required_formats": list(FORMATS),
        "manual_checklist_15_minutes": [
            {"id": key, "instruction": instruction, "result": "pending"}
            for key, instruction in MANUAL_CHECKLIST
        ],
        "blockers": blockers,
    }
    return report


def write_output(path: Path, report):
    if path.exists() or path.is_symlink():
        raise ValueError(f"--output must be a new regular file: {path}")
    with path.open("x", encoding="utf-8") as handle:
        json.dump(report, handle, indent=2, sort_keys=True)
        handle.write("\n")


def main(argv=None) -> int:
    args = parser().parse_args(argv)
    try:
        report = build_preflight(args)
        if args.output:
            write_output(args.output, report)
    except (OSError, ValueError, TypeError, RuntimeError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        return 2
    print(json.dumps(report, indent=2, sort_keys=True))
    return 0 if report["status"] == "ready_for_manual_observation" else 2


if __name__ == "__main__":
    raise SystemExit(main())
