"""Read-only GitHub check for the approved v0.0.4 release and its two pinned assets."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
from types import SimpleNamespace
from urllib.parse import quote

if __name__ == "__main__":
    sys.dont_write_bytecode = True

from a2_measured_timing import measured_header
from a2_release_timing import release_pair
import verify_live_host_receipt as live_gate
from stage_a2_calibration import MAX_RECORD_BYTES, checked_pins, open_directory, open_file
from validate_v004 import (BUNDLES, HEX64, VERSION, _read_a2_calibration_receipt, require,
                           require_retail_aax, require_retail_bundle_inventory, unique_fields, verify_archive_pins)

REPO = "repos/Generous-Corp/tone3000-on-pulp-native"
API = "https://api.github.com/" + REPO
TAG = "v" + VERSION
PACKAGE = f"TONE3000-{VERSION}.pkg"
# Source and Dawn stamps from the official SDK in the release README.
# A new SDK must explicitly qualify its own stamp before publication.
APPROVED_SDK_STAMPS = (
    "1.321.0", "235132f6f963a7aed8a2f1f8505a7eb780dca90f", "34b40be8613254ef6e726db2c1f856707f9fbfb5",
)


def github(path):
    data = subprocess.check_output(["ghread", "api", f"{REPO}/{path}"], timeout=60)
    return json.loads(data, object_pairs_hook=unique_fields)


def positive(value):
    return type(value) is int and value > 0


def checked_tag(refs, tag):
    """Validate every returned prefix match before looking up the exact release tag."""
    require(isinstance(refs, list), "invalid tag response")
    prefix = f"refs/tags/{tag}"
    objects = {}
    nodes = set()
    for row in refs:
        require(isinstance(row, dict), "invalid tag record")
        name, obj, node_id = row.get("ref"), row.get("object"), row.get("node_id")
        require(isinstance(name, str) and name.startswith(prefix) and name not in objects
                and isinstance(node_id, str) and node_id.strip() and node_id not in nodes
                and row.get("url") == f"{API}/git/{quote(name)}"
                and subprocess.run(["git", "check-ref-format", name], timeout=10).returncode == 0,
                "invalid or duplicate tag reference")
        require(isinstance(obj, dict), "invalid tag object")
        kind, sha = obj.get("type"), obj.get("sha")
        require(kind in ("commit", "tag", "tree", "blob") and isinstance(sha, str)
                and re.fullmatch("[0-9a-f]{40}", sha) and sha != "0" * 40
                and obj.get("url") == f"{API}/git/{kind}s/{sha}", "invalid tag target")
        nodes.add(node_id)
        objects[name] = obj
    return objects.get(prefix)


def verify_a2_pair(args, receipt):
    # Only the pinned installer supplies release provenance. Evidence paths
    # and independent approval pins come from the publication invocation.
    inputs = SimpleNamespace(**vars(args))
    for field in ("source", "pulp", "sdk", "vellum_version"):
        setattr(inputs, field, receipt[field])
    evidence = _read_a2_calibration_receipt(
        inputs, receipt["sdk_archive_sha256"], receipt["vellum_archive_sha256"])
    approval = evidence["approved"]
    pins = checked_pins(evidence["records"].values())
    records = {}
    with open_directory(args.a2_calibration_dir) as directory:
        require(sorted(os.listdir(directory)) == sorted(pins), "A2 calibration inventory mismatch")
        for name in pins:
            with open_file(directory, name) as (source, info):
                require(info.st_nlink == 1 and 0 < info.st_size <= MAX_RECORD_BYTES,
                        f"invalid A2 calibration record: {name}")
                records[name] = source.read(info.st_size + 1)
                require(len(records[name]) == info.st_size, f"A2 record changed while reading: {name}")

    inventory = {name.casefold(): (name, digest, len(records[name])) for name, digest in pins.items()}
    for path, fmt in BUNDLES.items():
        require(evidence["formats"][fmt] == (str(path / "Contents/Resources/A2Calibration"), inventory),
                f"{fmt}: A2 calibration inventory mismatch")

    # measured_header checks every record hash, cell and timing key before
    # release_pair evaluates the complete worker coverage on those same bytes.
    timing = evidence["timing"]
    measured_header(timing, pins, records, inputs.sdk, inputs.a2_calibration_provider_build)
    for raw in records.values():
        sdk = json.loads(raw)["sdk"]
        require(sdk["revision"] == inputs.pulp and sdk["dawn_revision"] == approval["dawn_revision"],
                "A2 calibration does not match the Pulp and Dawn revisions")
    require((inputs.sdk, inputs.pulp, approval["dawn_revision"]) == APPROVED_SDK_STAMPS,
            "A2 calibration does not match the approved SDK version, Pulp source and Dawn revision")
    pair = release_pair(timing, records)
    require(pair is not None and pair == receipt.get("a2_release_pair"),
            "missing or mismatched supported A2 Lite/Full pair in installer receipt")


def verify_live_cells(args):
    """Rerun the live collection against this installer receipt and the installed bundles.

    The collection check binds every cell to the receipt's package hash and source commit.
    """
    approved = live_gate.read_installer(args.receipt, args.receipt_sha256)
    require(HEX64.fullmatch(args.live_collection_sha256), "invalid live collection SHA-256")
    entries = live_gate.read_json(args.live_collection, args.live_collection_sha256)
    live_gate.verify_collection(approved, entries)
    return args.live_collection_sha256


def verify(args):
    data = args.receipt.read_bytes()
    require(hashlib.sha256(data).hexdigest() == args.receipt_sha256, "installer receipt SHA-256 mismatch")
    receipt = json.loads(data, object_pairs_hook=unique_fields)
    require(isinstance(receipt, dict) and receipt["version"] == VERSION and positive(receipt["package_size"])
            and HEX64.fullmatch(receipt["package_sha256"]) and re.fullmatch("[A-Z0-9]{10}", receipt["team"]),
            "invalid installer receipt")
    require_retail_aax(receipt)
    require_retail_bundle_inventory(receipt)
    verify_archive_pins(SimpleNamespace(**receipt), release=True)
    # Recheck both independent pins here so a legacy installer receipt
    # cannot qualify an uncalibrated rehearsal for publication.
    calibration = args.a2_calibration_receipt_sha256
    require(isinstance(calibration, str) and HEX64.fullmatch(calibration)
            and calibration != "0" * 64 and receipt.get("a2_calibration_receipt_sha256") == calibration,
            "missing or mismatched A2 calibration staging receipt SHA-256")
    timing = args.a2_timing_manifest_sha256
    require(isinstance(timing, str) and HEX64.fullmatch(timing) and timing != "0" * 64 and
            receipt.get("a2_timing_manifest_sha256") == timing,
            "missing or mismatched A2 timing manifest SHA-256")
    verify_a2_pair(args, receipt)
    live = verify_live_cells(args)
    source = receipt["source"]
    release_id = args.release_id
    require(all(map(positive, (release_id, args.package_id, args.checksum_id)))
            and args.package_id != args.checksum_id, "invalid release or asset IDs")

    # target_commitish is ignored if a tag already exists. A draft can still
    # lack a tag. The published tag must resolve directly to the approved SHA.
    target = checked_tag(github(f"git/matching-refs/tags/{TAG}"), TAG)
    draft = args.phase == "draft"
    require((draft and target is None) or (target is not None and target["type"] == "commit"
            and target["sha"] == source), "release tag does not match approved source")

    # Read the exact release last, inside the publisher's exclusive section.
    # This check neither changes GitHub nor provides a server-side write lock.
    release = github(f"releases/{release_id}")
    require(positive(release["id"]) and release["id"] == release_id
            and release["url"] == f"{API}/releases/{release_id}" and release["draft"] is draft
            and release["prerelease"] is False and release["tag_name"] == TAG
            and release["target_commitish"] == source, "release identity or state changed")
    digest = receipt["package_sha256"]
    checksum = f"{digest}  {PACKAGE}\n".encode("ascii")
    expected = {
        PACKAGE: (args.package_id, receipt["package_size"], digest),
        PACKAGE + ".sha256": (args.checksum_id, len(checksum), hashlib.sha256(checksum).hexdigest()),
    }
    assets = release["assets"]
    require(isinstance(assets, list) and len(assets) == 2
            and {asset["name"] for asset in assets} == set(expected), "release asset inventory changed")
    for asset in assets:
        asset_id, size, sha = expected[asset["name"]]
        require(positive(asset["id"]) and asset["id"] == asset_id and positive(asset["size"])
                and asset["url"] == f"{API}/releases/assets/{asset_id}" and asset["state"] == "uploaded"
                and asset["size"] == size and asset["digest"] == f"sha256:{sha}", "release asset changed")
    return {"phase": args.phase, "release_id": release_id, "source": source, "tag": TAG,
            "receipt_sha256": args.receipt_sha256, "a2_calibration_receipt_sha256": calibration,
            "a2_timing_manifest_sha256": timing, "live_collection_sha256": live, "assets": expected}


class EvidenceInput(argparse.Action):
    """Reject ambiguous evidence instead of letting the last option win."""
    def __call__(self, parser, namespace, values, option_string=None):
        if getattr(namespace, self.dest) is not None:
            parser.error(f"duplicate {option_string}")
        setattr(namespace, self.dest, values)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--phase", required=True, action=EvidenceInput, choices=("draft", "public"))
    parser.add_argument("--receipt", required=True, action=EvidenceInput, type=Path)
    parser.add_argument("--receipt-sha256", required=True, action=EvidenceInput)
    parser.add_argument("--a2-calibration-receipt", required=True, action=EvidenceInput, type=Path)
    parser.add_argument("--a2-calibration-receipt-sha256", required=True, action=EvidenceInput,
                        help="independently approved digest of the five-format A2 staging receipt")
    parser.add_argument("--a2-calibration-provider-build", required=True, action=EvidenceInput)
    parser.add_argument("--a2-calibration-dir", required=True, action=EvidenceInput, type=Path,
                        help="absolute A2Calibration directory containing exactly the pinned records")
    parser.add_argument("--a2-timing-manifest", required=True, action=EvidenceInput, type=Path)
    parser.add_argument("--a2-timing-manifest-sha256", required=True, action=EvidenceInput,
                        help="independent SHA-256 of the approved A2 observations")
    parser.add_argument("--live-collection", required=True, action=EvidenceInput, type=Path,
                        help="live-host collection of every cell in live_required_cells.tsv")
    parser.add_argument("--live-collection-sha256", required=True, action=EvidenceInput)
    parser.add_argument("--release-id", required=True, action=EvidenceInput, type=int)
    parser.add_argument("--package-id", required=True, action=EvidenceInput, type=int)
    parser.add_argument("--checksum-id", required=True, action=EvidenceInput, type=int)
    try:
        result = verify(parser.parse_args(argv))
    except RecursionError:
        sys.exit("FAIL: JSON nesting exceeds the parser limit")
    except (OSError, ValueError, KeyError, TypeError, AttributeError, subprocess.SubprocessError) as error:
        sys.exit(f"FAIL: {error}")
    print(json.dumps(result, sort_keys=True))


if __name__ == "__main__":
    main()
