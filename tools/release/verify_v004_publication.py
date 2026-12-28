"""Read-only GitHub check for the approved v0.0.4 release and its two pinned assets."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
from types import SimpleNamespace
from urllib.parse import quote

if __name__ == "__main__":
    sys.dont_write_bytecode = True

from a2_release_timing import supported_pair
from validate_v004 import HEX64, VERSION, require, require_retail_aax, unique_fields, verify_archive_pins

REPO = "repos/Generous-Corp/tone3000-on-pulp-native"
API = "https://api.github.com/" + REPO
TAG = "v" + VERSION
PACKAGE = f"TONE3000-{VERSION}.pkg"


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


def verify(args):
    data = args.receipt.read_bytes()
    require(hashlib.sha256(data).hexdigest() == args.receipt_sha256, "installer receipt SHA-256 mismatch")
    receipt = json.loads(data, object_pairs_hook=unique_fields)
    require(isinstance(receipt, dict) and receipt["version"] == VERSION and positive(receipt["package_size"])
            and HEX64.fullmatch(receipt["package_sha256"]) and re.fullmatch("[A-Z0-9]{10}", receipt["team"]),
            "invalid installer receipt")
    require_retail_aax(receipt)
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
    # Older pinned receipts could include both digests but link only Lite.
    pair = receipt.get("a2_release_pair")
    require(isinstance(pair, list) and len(pair) == 2 and supported_pair(pair) == pair,
            "missing or invalid supported A2 Lite/Full pair in installer receipt")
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
            "a2_timing_manifest_sha256": timing, "assets": expected}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--phase", required=True, choices=("draft", "public"))
    parser.add_argument("--receipt", required=True, type=Path)
    parser.add_argument("--receipt-sha256", required=True)
    parser.add_argument("--a2-calibration-receipt-sha256", required=True,
                        help="independently approved digest of the five-format A2 staging receipt")
    parser.add_argument("--a2-timing-manifest-sha256", required=True,
                        help="independent SHA-256 of the approved A2 observations")
    parser.add_argument("--release-id", required=True, type=int)
    parser.add_argument("--package-id", required=True, type=int)
    parser.add_argument("--checksum-id", required=True, type=int)
    try:
        result = verify(parser.parse_args(argv))
    except (OSError, ValueError, KeyError, TypeError, AttributeError, subprocess.SubprocessError) as error:
        sys.exit(f"FAIL: {error}")
    print(json.dumps(result, sort_keys=True))


if __name__ == "__main__":
    main()
