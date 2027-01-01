#!/usr/bin/env python3
"""Check one approved installed format before its manual live-host session.

This read-only command never launches a host, loads a plug-in, signs in, records
audio or creates a live receipt. Every cell still needs independent observation.
"""
from __future__ import annotations

from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import plistlib
import re
import stat
import subprocess
from xml.parsers.expat import ExpatError

import live_a2_evidence as private
import validate_v004 as installer
import verify_live_host_receipt as gate
from live_receipt_schema import digest_value, object_value, observation_value, require, text_value


CHECKLIST = (
    "Match the running host or helper PID, process start, module path, device, inode and SHA-256.",
    "Verify catalog load, model changes and state after a fresh host restart.",
    "Observe A2 Lite, then switch the same instances to A2 Full. Keep the screenshots.",
    "Record measured latency, full tail, output SHA-256, group membership and output order.",
    "Record the actual engine, eligibility, reason, deadlines, fallback and exact GPU status.",
    "Check editor open, close and reopen separately from audio. Record any dialog or error.",
    "Observe sign-in and logout once per format, in its sign-in record. Keep account data out of receipts.",
    "Pin a separate completed observation for this format, rate, block size and instance count.",
)

A2_TIERS = tuple(gate.A2_MODEL_IDS)
BLOCKED_TIER_CELLS = {cell for cell in gate.CELLS if cell[0] == "Standalone" and cell[3] == 4}
STANDALONE_TIER_REASON = (
    "Four-instance Standalone tier cells require four independent GPU processors in one app process. "
    "Four app copies have only one GPU owner and prove the baseline only. "
    "Standalone one-instance rows remain usable."
)
# The Standalone prints this and embeds it only when it can run four independent processors in one
# app process (native/src/QuadProcessor.hpp, started with --a2-lanes 4 --a2-heard-lane 0). The installed module itself is
# read and pinned by this command, so the marker describes exactly the bytes under test. The live
# verifier still requires the process and processor IDs in every four-instance receipt and capture.
QUAD_LANES_MARKER = b"tone3000.standalone-quad-lanes.v1"


def quad_lanes_arguments(tier):
    tier_option = {"A2Lite": "lite", "A2Full": "full"}[tier]
    return ("--a2-lanes 4 --a2-heard-lane 0 --model '<pinned-a2-model>' "
            f"--a2-tier {tier_option} --a2-gpu on --a2-lane-fixture '<fixture-wav>' "
            "--a2-lane-fixture-sha256 '<fixture-sha256>' --a2-lane-evidence '<evidence-directory>'")


QUAD_LANES_START = ("For each four-instance row, start the app with the arguments given on that row. "
                    "Replace the quoted placeholders with the pinned A2 model path, fixture WAV path, its SHA-256, "
                    "and a new, nonexistent evidence output directory, respectively. Never reuse an evidence directory, "
                    "including after restarting audio. For 48000 Hz use the original pinned fixture "
                    "and its digest; for 44100 or 96000 Hz use the derived fixture for that rate and its digest. "
                    "Keep paths shell-quoted. One-instance rows use the ordinary launch. "
                    "Use the app's own settings to stop and restart audio.")


def has_quad_lanes_marker(module_bytes):
    """True only for exactly one complete NUL-delimited C string equal to the marker.

    A substring test would accept near matches such as a later version ("...v10"), a suffixed
    or prefixed string ("...v1-disabled", "no-..."), so the marker must be a whole literal and
    must not appear anywhere else in the module.
    """
    literal = b"\0" + QUAD_LANES_MARKER + b"\0"
    return module_bytes.count(QUAD_LANES_MARKER) == 1 and module_bytes.count(literal) == 1


def receipt_field_sets(fmt, on_cpu, a2_tier):
    """Return the verifier's required and allowed top-level receipt fields."""
    if a2_tier is not None:
        # Every key in the closed tier schema is checked in a completed cell.
        return gate.live_a2_capture.RECEIPT_FIELDS, gate.live_a2_capture.RECEIPT_FIELDS
    required = (gate.ORDINARY_RECEIPT_FIELDS.difference(
        gate.TIER_STATED_FIELDS, gate.cpu_absent_fields(fmt) if on_cpu else (),
        {"a1_gpu_binding", "a1_gpu_observation", "render_source"}))
    # The CPU release adds an A1 observation only in its one-instance cell.
    allowed = required | {"render_source"} | ({"a1_gpu_observation"} if on_cpu else set())
    return required, allowed


def collection_requirements(release_version, a2_tier, standalone_lanes=False):
    """Describe collection inputs without claiming any collection evidence exists.

    Only a Standalone preflight whose module carries the four-lane marker can say the four-instance
    Standalone tier cells are collectable. Any other preflight cannot know, so it keeps them blocked."""
    if release_version != "0.0.5":
        return None
    return [
        {"name": name, "a2_tier": tier, "cell_count": len(gate.CELLS),
         "capture_required": tier is not None,
         "collection_entry_fields": sorted(gate.CELL_INPUTS if tier is not None else gate.ORDINARY_INPUTS),
         "requested": tier == a2_tier,
         "status": "blocked" if tier and not standalone_lanes else "pending",
         "blocked_cell_count": len(BLOCKED_TIER_CELLS) if tier and not standalone_lanes else 0,
         **({"reason": STANDALONE_TIER_REASON} if tier and not standalone_lanes else {})}
        for name, tier in (("baseline", None), ("A2Lite", "A2Lite"), ("A2Full", "A2Full"))
    ]


def manual_checklist(fmt, on_cpu, a2_tier=None, standalone_lanes=False):
    """The steps for one format. A test of A2 on the CPU records only what the operator sees and hears."""
    alone = fmt == "Standalone"
    if a2_tier is not None:
        scope = ("Use only the pending one-instance rows. " if alone and not standalone_lanes else
                 QUAD_LANES_START + " " if alone else "")
        return (*CHECKLIST[:2],
                f"{scope}Observe {a2_tier} on the GPU. Pin the independent callback capture for every lane.",
                *CHECKLIST[3:])
    if not on_cpu:
        if alone:
            return (*CHECKLIST[:2], CHECKLIST[2] + " For four-instance baseline rows, use four app copies "
                    "with one GPU owner and three on CPU.", *CHECKLIST[3:])
        return CHECKLIST
    changed = {
        CHECKLIST[2]: CHECKLIST[2] + " In the one-instance test, then play the A1 model with GPU on.",
        CHECKLIST[3]: ("Play a live input. Listen until the tail has ended." if alone else
                       "Play the pinned fixture to its end. Listen until the tail has ended.")
                      + (" For each tier, record the delay Pro Tools shows for the plug-in." if fmt == "AAX" else "")
                      + " Record group membership and playback order.",
        CHECKLIST[4]: "Record the engine, eligibility, reason and exact GPU status. Report any audible gap or host overload.",
    }
    if alone:
        changed[CHECKLIST[5]] = "Quit and reopen the app: closing its window quits it. Record any dialog or error."
    return tuple(changed.get(step, step) for step in CHECKLIST)


def check_signature(bundle, team, authority):
    require(re.fullmatch(rf"Developer ID Application: [^\n]+ \({team}\)", authority),
            "expected the approved Developer ID Application team")
    requirement = (f'anchor apple generic and certificate leaf[subject.OU] = "{team}" '
                   'and certificate leaf[field.1.2.840.113635.100.6.1.13] exists')
    subprocess.run(["/usr/bin/codesign", "--verify", "--deep", "--strict", "-R=" + requirement,
                    str(bundle)], check=True, capture_output=True, timeout=60)
    display = subprocess.run(["/usr/bin/codesign", "-dvv", str(bundle)], check=True,
                             capture_output=True, text=True, timeout=10)
    leaf = next((line for line in display.stderr.splitlines() if line.startswith("Authority=")), None)
    require(leaf == "Authority=" + authority, "installed signing identity differs from inventory")


def check_host(manifest, fmt):
    name = gate.HOSTS[fmt]
    row = object_value(manifest["hosts"][name], name)
    require(row.get("present") is True and "error" not in row, f"{name} host missing or malformed")
    identity = {key: text_value(row.get(key), key) for key in gate.HOST_FIELDS}
    path = Path(identity["path"])
    require(path.is_absolute() and ".." not in path.parts and path.suffix == ".app",
            "expected an absolute host app path")
    info = gate.host_plist(path)
    require(info["CFBundleIdentifier"] == identity["bundle_id"] == gate.HOST_IDS[name]
            and info["CFBundleShortVersionString"] == identity["version"]
            and info["CFBundleVersion"] == identity["build"], f"{name} host identity changed")
    if fmt == "Standalone":
        require(identity["path"] == manifest["plugin"]["path"], "standalone must be its own host")
    return identity


def check_fixture(row):
    observation_value(row, "fixture")
    path = Path(text_value(row.get("path"), "fixture path"))
    require(all(row.get(k) is True for k in ("present", "readable", "valid_pinned_stereo_48k"))
            and path.is_absolute() and path.is_file() and row.get("channels") == 2
            and row.get("sample_rate_hz") == 48000
            and row.get("expected_sha256") == row.get("sha256") == gate.PINNED_FIXTURE_SHA256
            and gate.bundle_sha256(path) == gate.PINNED_FIXTURE_SHA256,
            "expected the pinned stereo 48 kHz fixture")


def check_inputs(args):
    require(args.a2_tier is None or args.release_version == "0.0.5",
            "an A2 tier preflight requires release version 0.0.5")
    approved = gate.read_installer(args.installer_receipt, args.installer_receipt_sha256,
                                   release_version=args.release_version)
    # The live verifier also reads historical generic fixtures. Publication is stricter.
    on_cpu = installer.a2_on_cpu_for_version(args.release_version)
    if on_cpu:
        require({k: v for k, v in vars(approved).items() if k.startswith("a2_")} == {"a2_execution": "cpu"},
                "v0.0.4 requires a2_execution=cpu and no other a2_ installer fields")
    pin = digest_value(args.manifest_sha256, "manifest SHA-256")
    manifest = object_value(gate.read_json(args.manifest, pin), "manifest")
    claims = object_value(manifest["claims"], "inventory claims")
    require(manifest.get("status") == "prepared_only"
            and set(claims) == {"live_host_verification", "realtime_a2"}
            and all(value is False for value in claims.values()), "expected a prepared inventory only")
    created = text_value(manifest.get("created_utc"), "manifest creation time")
    timestamp = gate.timestamp_value(created.removesuffix("+00:00") + "Z" if created.endswith("+00:00") else created)
    require(timestamp <= datetime.now(timezone.utc) + gate.MAX_FUTURE_SKEW, "inventory is in the future")
    gate.check_matrix(object_value(manifest["matrix"], "matrix"))
    source = object_value(manifest["provenance"], "provenance")
    require(set(source) <= gate.PROVENANCE_FIELDS and all(v is None or type(v) is str for v in source.values()),
            "unexpected fields in provenance")
    observation_value(source, "provenance")
    expected = dict(source_commit=approved.source, pulp_version=approved.sdk, pulp_source_commit=approved.pulp,
                    pulp_sdk_archive_sha256=approved.sdk_archive_sha256, vellum_version=approved.vellum_version,
                    vellum_archive_sha256=approved.vellum_archive_sha256)
    require(all(source.get(k) == v for k, v in expected.items()), "provenance differs from approved installer")
    authority = text_value(source.get("codesign_identity"), "signing inventory")
    plugin = object_value(manifest["plugin"], "plug-in")
    observation_value(plugin, "plug-in")
    fmt = text_value(plugin.get("format"), "format")
    require(fmt in gate.INSTALLED, "unsupported format")
    bundle = gate.INSTALLED[fmt]
    payload = digest_value(args.payload_bundle_sha256, "approved payload bundle SHA-256")
    require(plugin.get("exists") is True and plugin.get("path") == str(bundle),
            "unexpected installed bundle path")
    if fmt == "AAX":
        require(payload == approved.pace_verified_aax_sha256, "AAX differs from PACE-verified payload")
    require(payload == approved.bundle_sha256_by_format[fmt], "bundle differs from pinned installer payload")
    require(plugin.get("sha256") == payload == gate.bundle_sha256(bundle),
            "installed bundle, inventory and approved payload must match")
    module = bundle / "Contents/MacOS" / installer.NAME
    entry = module.lstat()
    require(stat.S_ISREG(entry.st_mode) and entry.st_mode & 0o111 and entry.st_size > 0,
            "expected a regular executable")
    module_bytes = gate.read_regular_file(module, entry)
    module_sha = hashlib.sha256(module_bytes).hexdigest()
    standalone_lanes = fmt == "Standalone" and has_quad_lanes_marker(module_bytes)
    installer.check_bundle_identity(bundle, fmt, release_version=approved.version)
    record = gate.read_json(bundle / "Contents/Resources/pulp-build-info.json")
    installer.check_build_info(record, fmt, approved, approved.sdk_archive_sha256,
                               approved.vellum_archive_sha256, release_version=approved.version)
    check_signature(bundle, approved.team, authority)
    check_fixture(object_value(manifest["fixture"], "fixture"))
    host = check_host(manifest, fmt)
    require(gate.bundle_sha256(bundle) == payload and os.path.samestat(module.lstat(), entry),
            "bundle changed during preflight")
    a2_tier = args.a2_tier
    required_fields, allowed_fields = receipt_field_sets(fmt, on_cpu, a2_tier)
    required_cells = gate.release_cells(approved)
    cells = []
    for cell in sorted(required_cells):
        name, rate, block, instances = cell
        if name != fmt:
            continue
        row = {"sample_rate": rate, "block_size": block, "instance_count": instances,
               "result": "pending", "a1_gpu_observation": on_cpu and instances == 1}
        if a2_tier is not None and standalone_lanes and instances == 4:
            row["launch_arguments"] = quad_lanes_arguments(a2_tier)  # Only the explicit four-processor rows.
        if a2_tier is not None and cell in BLOCKED_TIER_CELLS and not standalone_lanes:
            row.update(result="blocked", reason=STANDALONE_TIER_REASON)
        cells.append(row)
    report = {
        "status": "ready_for_manual_observation",
        "installer_receipt_sha256": args.installer_receipt_sha256, "manifest_sha256": pin,
        "package_sha256": approved.package_sha256, "provenance": expected,
        "format": fmt, "host": gate.HOSTS[fmt], "host_identity": host,
        "fixture_sha256": gate.PINNED_FIXTURE_SHA256,
        "installed_bundle": {"path": str(bundle), "sha256": payload, "codesign_identity": authority},
        "installed_module": {"path": str(module), "sha256": module_sha,
                             "device": entry.st_dev, "inode": entry.st_ino},
        "manual_checklist": [{"instruction": step, "result": "pending"}
                             for step in manual_checklist(fmt, on_cpu, a2_tier, standalone_lanes)],
        "cells": cells,
        "required_receipt_fields": sorted(required_fields),
        "allowed_receipt_fields": sorted(allowed_fields),
        "required_collection_entry_fields": sorted(gate.CELL_INPUTS if a2_tier else gate.ORDINARY_INPUTS),
        "required_collection_size": len(required_cells),
    }
    if any(row["result"] == "blocked" for row in cells):
        report.update(status="blocked", reason=STANDALONE_TIER_REASON)
    if standalone_lanes:
        report["standalone_four_lane"] = {"marker": QUAD_LANES_MARKER.decode(), "status": "present_in_module"}
    if a2_tier is not None:
        producer = gate.live_a2_replay.load_producer(gate.read_regular_file)
        producer.fixture_tool()
        report.update(
            a2_tier=a2_tier,
            a2_capture={"required": True, "status": "pending"},
            a2_replay={"required": True, "schema": gate.live_a2_replay.SCHEMA,
                       "producer_sha256": gate.live_a2_replay.PRODUCER_SHA256,
                       "fixture_tool_sha256": producer.FIXTURE_TOOL_SHA256,
                       "input_fields": [*gate.live_a2_replay.INPUTS, "raw_lanes"],
                       "raw_filename": gate.live_a2_replay.RAW_FILENAME,
                       "lane_pins": "a2_raw_lane_sha256 in instance order",
                       "quad_fields": ["quad_evidence", "fixture_source"],
                       "derived_quad_fields": ["fixture_record", "fixture_derived_dir"]},
            a2_model_identity={
                "tier": a2_tier, "model_id": gate.A2_MODEL_IDS[a2_tier],
                "model_sha256": gate.A2_MODEL_SHA256,
                "status": "expected_pinned_identity",
            },
        )
    collections = collection_requirements(args.release_version, a2_tier, standalone_lanes)
    if collections is not None:
        report["required_collections"] = collections
    return report


def main(argv=None):
    parser = private.EvidenceParser(prog="live_host_preflight.py", description=__doc__, allow_abbrev=False)
    gate.add_release_version(parser)
    parser.add_argument("--installer-receipt", type=Path, required=True)
    parser.add_argument("--installer-receipt-sha256", required=True)
    parser.add_argument("--manifest", type=Path, required=True)
    parser.add_argument("--manifest-sha256", required=True)
    parser.add_argument("--payload-bundle-sha256", required=True,
                        help="independent signed bundle fingerprint from the approved expanded package")
    parser.add_argument("--a2-tier", choices=A2_TIERS,
                        help="request a prepared preflight for one explicit A2 tier")
    args = parser.parse_args(argv)
    try:
        report = check_inputs(args)
    except (OSError, ValueError, KeyError, TypeError, AttributeError, RecursionError, OverflowError,
            ExpatError, plistlib.InvalidFileException, EOFError, subprocess.SubprocessError) as error:
        report = {"status": "blocked", "reason": gate.evidence_error(error)}
    report.update(schema="tone3000.live-host-preflight.v1",
                  preflight_timestamp_utc=datetime.now(timezone.utc).isoformat().replace("+00:00", "Z"),
                  claims={"live_host_verification": False, "realtime_a2": False},
                  manual_observations_required=True)
    print(json.dumps(report, indent=2, sort_keys=True))
    return 0 if report["status"] == "ready_for_manual_observation" else 2


if __name__ == "__main__":
    raise SystemExit(main())
