"""Read-only GitHub check for an approved TONE3000 release and its pinned assets."""
import argparse
from collections import Counter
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
import live_a2_evidence as private
import verify_live_host_receipt as live_gate
import validate_v004 as installer
import preview_v005 as preview
from stage_a2_calibration import (MAX_RECORD_BYTES, RELEASE_A2_PAIRS, checked_pins, open_directory,
                                  open_file, require_release_pair)
from validate_v004 import (BUNDLES, HEX64, VERSION, _read_a2_calibration_receipt,
                           require_retail_aax, require_retail_bundle_inventory, unique_fields, verify_archive_pins)

PAIR_ERROR = "missing or mismatched supported A2 Lite/Full pair in installer receipt"
REPO = "repos/Generous-Corp/tone3000-on-pulp-native"
API = "https://api.github.com/" + REPO
# The annotated v0.0.5 tag identifies the earlier test candidate. Preserve it.
# Product versions and installer filenames stay numeric across release revisions.
RELEASE_TAGS = {"0.0.4": "v0.0.4", "0.0.5": "v0.0.5-r1"}
# Source and Dawn stamps from the official SDK in the release README.
# A new SDK must explicitly qualify its own stamp before publication.
APPROVED_SDK_STAMPS = (
    "1.321.0", "235132f6f963a7aed8a2f1f8505a7eb780dca90f", "34b40be8613254ef6e726db2c1f856707f9fbfb5",
)

APPROVED_SDK_STAMPS_V005 = (
    "1.333.0", "ea830d94af0ac49c5d88d86804153b318785a8be", "34b40be8613254ef6e726db2c1f856707f9fbfb5",
)

A2_INPUTS = ("a2_calibration_receipt", "a2_calibration_receipt_sha256", "a2_calibration_provider_build",
             "a2_calibration_dir", "a2_timing_manifest", "a2_timing_manifest_sha256")
A2_COLLECTIONS = (("A2Lite", "a2_lite_collection"), ("A2Full", "a2_full_collection"))
CPU_CHECK_INPUTS = ("a2_cpu_report", "a2_cpu_report_sha256", "a2_cpu_check_sha256")
# The only problem that allows a repeat, as the check writes it. Wrong sound never does.
LATE = re.compile(r"[a-z0-9 _-]+: [1-9][0-9]* late callbacks \(longest took [0-9]+ us, latest began [0-9]+ us late\)")
CPU_CHECK_FORMATS = {".vst3": "VST3", ".clap": "CLAP", ".component": "AU"}
CPU_CHECK_SETTINGS = {f"{tier}-{rate}-{frames}-{instances}" for tier in ("lite", "full")
                      for rate in (44100, 48000, 96000) for frames in (32, 64, 128) for instances in (1, 4)}
MAX_JSON_NESTING = 128


class PublicationError(ValueError):
    """Publication checks use fixed messages and release-controlled labels only."""


def require(condition, diagnostic):
    if not condition:
        raise PublicationError(diagnostic)


def publication_error(error):
    if isinstance(error, PublicationError):
        return str(error)
    if isinstance(error, ValueError):
        # External calibration errors may include private paths, names or digests.
        # Preserve just the reason, without copying any part of the supplied value.
        for reason in ("A2 calibration receipt SHA-256 mismatch", "A2 timing manifest SHA-256 mismatch",
                       "duplicate A2 calibration record", "manifest and pin digest mismatch",
                       "no selectable timing window", "staged record hash mismatch",
                       "A2 calibration receipt provenance", "held Pulp SDK version",
                       "held Pulp SDK archive", "reviewed target GPU"):
            if reason in str(error):
                return reason
        for version in installer.RELEASE_VERSIONS:
            reason = f"expected an approved SDK pin for installer {version}"
            if str(error).startswith(reason):
                return reason
    return live_gate.evidence_error(error)


def github(path):
    data = subprocess.check_output(["ghread", "api", f"{REPO}/{path}"], timeout=60)
    return json.loads(data, object_pairs_hook=unique_fields)


def positive(value):
    return type(value) is int and value > 0


def check_json_nesting(value):
    """Reject deeply nested receipt values before schema validation or API access."""
    pending = [(value, 0)]
    while pending:
        current, depth = pending.pop()
        require(depth <= MAX_JSON_NESTING, "JSON nesting exceeds the parser limit")
        if isinstance(current, dict):
            pending.extend((child, depth + 1) for child in current.values())
        elif isinstance(current, list):
            pending.extend((child, depth + 1) for child in current)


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


def verify_a2_pair(args, receipt, release_version):
    # Only the pinned installer supplies release provenance. Evidence paths
    # and independent approval pins come from the publication invocation.
    inputs = SimpleNamespace(**vars(args))
    for field in ("source", "pulp", "sdk", "sdk_archive_sha256", "vellum_version",
                  "vellum_archive_sha256"):
        setattr(inputs, field, receipt[field])
    inputs.release_version = release_version
    evidence = _read_a2_calibration_receipt(
        inputs, receipt["sdk_archive_sha256"], receipt["vellum_archive_sha256"])
    approval = evidence["approved"]
    pins = checked_pins(evidence["records"].values())
    require_release_pair(release_version, pins)
    records = {}
    with open_directory(args.a2_calibration_dir) as directory:
        require(sorted(os.listdir(directory)) == sorted(pins), "A2 calibration inventory mismatch")
        for name in pins:
            with open_file(directory, name) as (source, info):
                require(info.st_nlink == 1 and 0 < info.st_size <= MAX_RECORD_BYTES,
                        "invalid A2 calibration record")
                records[name] = source.read(info.st_size + 1)
                require(len(records[name]) == info.st_size, "A2 record changed while reading")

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
    inputs.release_version = release_version
    verify_archive_pins(inputs, release=True)
    stamps = {"0.0.4": APPROVED_SDK_STAMPS, "0.0.5": APPROVED_SDK_STAMPS_V005}[release_version]
    require(stamps is not None and (inputs.sdk, inputs.pulp, approval["dawn_revision"]) == stamps,
            "A2 calibration does not match the approved SDK version, Pulp source and Dawn revision")
    pair = release_pair(timing, records)
    require(pair is not None and pair == receipt.get("a2_release_pair"),
            PAIR_ERROR)
    require(pair == list(RELEASE_A2_PAIRS[release_version]),
            "installer A2 pair is not the reviewed calibration pair for this release")


def verify_live_cells(args):
    """Rerun the live collection against this installer receipt and the installed bundles.

    The collection check binds every cell to the receipt's package hash and source commit.
    """
    release_version = installer.expected_release_version(args)
    on_cpu = installer.a2_on_cpu_for_version(release_version)
    approved = live_gate.read_installer(args.receipt, args.receipt_sha256, release_version=release_version)
    require(HEX64.fullmatch(args.live_collection_sha256), "invalid live collection SHA-256")
    entries = live_gate.read_json(args.live_collection, args.live_collection_sha256)
    live_gate.verify_collection(approved, entries)
    # The ordinary matrix checks both tiers' UI and audio observations. Each
    # explicit tier additionally binds callback captures to installed calibration.
    if not on_cpu:
        for tier, field in A2_COLLECTIONS:
            pin = getattr(args, field + "_sha256")
            require(isinstance(pin, str) and HEX64.fullmatch(pin) and pin != "0" * 64,
                    f"invalid {tier} collection SHA-256")
            entries = live_gate.read_json(getattr(args, field), pin)
            live_gate.verify_collection(approved, entries, a2_tier=tier, evidence=args)
    return args.live_collection_sha256


def verify(args):
    release_version = installer.expected_release_version(args)
    on_cpu = installer.a2_on_cpu_for_version(release_version)
    data = private.read_input(args.receipt, private.JSON_LIMIT, "installer receipt")
    require(hashlib.sha256(data).hexdigest() == args.receipt_sha256, "installer receipt SHA-256 mismatch")
    receipt = json.loads(data, object_pairs_hook=unique_fields)
    check_json_nesting(receipt)
    require(isinstance(receipt, dict) and receipt.get("version") == release_version
            and positive(receipt["package_size"])
            and HEX64.fullmatch(receipt["package_sha256"]) and re.fullmatch("[A-Z0-9]{10}", receipt["team"]),
            f"installer receipt does not match requested release {release_version}")
    require_retail_aax(receipt)
    require_retail_bundle_inventory(receipt)
    require("release_version" not in receipt, "unexpected installer release_version override")
    verify_archive_pins(SimpleNamespace(**receipt, release_version=release_version), release=True)
    policy = "preview" if installer.preview_requested(args) else "strict"
    require(receipt.get("release_class", "strict") == policy, "installer release class mismatch")
    if policy == "preview":
        host = preview.check_host(args, receipt, require)
        return verify_release(args, receipt, None, None, None, release_version, preview_host=host)
    # Recheck both independent pins here so a legacy installer receipt
    # cannot qualify an uncalibrated rehearsal for publication.
    calibration = getattr(args, "a2_calibration_receipt_sha256", None)
    timing = getattr(args, "a2_timing_manifest_sha256", None)
    if on_cpu:
        require({k: v for k, v in receipt.items() if k.startswith("a2_")} == {"a2_execution": "cpu"}
                and all(getattr(args, name, None) is None for name in A2_INPUTS),
                f"{release_version} needs an installer receipt for A2 on the CPU and no A2 calibration or timing")
        verify_cpu_report(args, receipt)
    else:
        require("a2_execution" not in receipt, "the installer receipt is for A2 on the CPU")
        require(all(getattr(args, name, None) is None for name in CPU_CHECK_INPUTS),
                "an A2 CPU sound report cannot stand in for A2 on the GPU")
        verify_a2_pins(args, receipt, calibration, timing, release_version)
    live = verify_live_cells(args)
    result = verify_release(args, receipt, calibration, timing, live, release_version)
    if not on_cpu:
        for _, field in A2_COLLECTIONS:
            result[field + "_sha256"] = getattr(args, field + "_sha256")
    return result


def only_late(problems):
    return (isinstance(problems, list) and bool(problems)
            and all(isinstance(text, str) and LATE.fullmatch(text) for text in problems))


def verify_cpu_report(args, receipt):
    """Require the passed A2 CPU sound report of exactly the shipped VST3, CLAP and AU bundles.

    The caller pins the report and, separately, the approved check that wrote it.
    """
    for name in CPU_CHECK_INPUTS[1:]:
        pin = getattr(args, name)
        require(isinstance(pin, str) and HEX64.fullmatch(pin) and pin != "0" * 64, f"invalid {name}")
    report = live_gate.read_json(args.a2_cpu_report, args.a2_cpu_report_sha256)
    require(isinstance(report, dict) and report.get("mode") == "a2-on-cpu", "expected an A2 CPU sound report")
    require(report.get("check") == args.a2_cpu_check_sha256, "another check wrote the A2 CPU sound report")
    require(report.get("model") == live_gate.A2_MODEL_SHA256, "the A2 CPU sound report used another model")
    require(report.get("passed") is True and report.get("unchanged") is True
            and report.get("bundle_problems") == [] and report.get("status_problems") == [],
            "the A2 CPU sound report did not pass")
    bundles = report["bundles"]
    formats = [CPU_CHECK_FORMATS.get(Path(path).suffix) for path in bundles]
    require(len(formats) == 3 and set(formats) == set(CPU_CHECK_FORMATS.values()),
            "the A2 CPU sound report needs one VST3, one CLAP and one AU")
    for fmt, digest in zip(formats, bundles.values()):
        require(digest == receipt["bundle_sha256_by_format"][fmt], f"the A2 CPU sound report is for another {fmt} bundle")
    # A setting may be repeated only after late callbacks with the right sound, at most twice.
    # Its last run counts.
    last, count = {}, Counter()
    for run in report["runs"]:
        before = last.get(run["key"])
        count[run["key"]] += 1
        require(before is None or before["passed"] is False and before.get("repeatable") is True
                and only_late(before["problems"]) and count[run["key"]] <= 3,
                "unexpected repeat in the A2 CPU sound report")
        last[run["key"]] = run
    require(set(last) == {f"{suffix[1:]}-{setting}" for suffix in CPU_CHECK_FORMATS for setting in CPU_CHECK_SETTINGS}
            and all(run["passed"] is True and run["problems"] == [] for run in last.values()),
            "the A2 CPU sound report needs all 36 settings passed for each format")


def verify_a2_pins(args, receipt, calibration, timing, release_version):
    require(isinstance(calibration, str) and HEX64.fullmatch(calibration)
            and calibration != "0" * 64 and receipt.get("a2_calibration_receipt_sha256") == calibration,
            "missing or mismatched A2 calibration staging receipt SHA-256")
    require(isinstance(timing, str) and HEX64.fullmatch(timing) and timing != "0" * 64 and
            receipt.get("a2_timing_manifest_sha256") == timing,
            "missing or mismatched A2 timing manifest SHA-256")
    verify_a2_pair(args, receipt, release_version)


def verify_release(args, receipt, calibration, timing, live, release_version, *, preview_host=None):
    source = receipt["source"]
    tag = RELEASE_TAGS[release_version]
    package = f"TONE3000-{release_version}.pkg"
    release_id = args.release_id
    require(all(map(positive, (release_id, args.package_id, args.checksum_id)))
            and args.package_id != args.checksum_id, "invalid release or asset IDs")

    # target_commitish is ignored if a tag already exists. A draft can still
    # lack a tag. The published tag must resolve directly to the approved SHA.
    target = checked_tag(github(f"git/matching-refs/tags/{tag}"), tag)
    draft = args.phase == "draft"
    require((draft and target is None) or (target is not None and target["type"] == "commit"
            and target["sha"] == source), "release tag does not match approved source")

    # Read the exact release last, inside the publisher's exclusive section.
    # This check neither changes GitHub nor provides a server-side write lock.
    release = github(f"releases/{release_id}")
    require(positive(release["id"]) and release["id"] == release_id
            and release["url"] == f"{API}/releases/{release_id}" and release["draft"] is draft
            and release["prerelease"] is False and release["tag_name"] == tag
            and release["target_commitish"] == source, "release identity or state changed")
    digest = receipt["package_sha256"]
    checksum = f"{digest}  {package}\n".encode("ascii")
    expected = {
        package: (args.package_id, receipt["package_size"], digest),
        package + ".sha256": (args.checksum_id, len(checksum), hashlib.sha256(checksum).hexdigest()),
    }
    assets = release["assets"]
    require(isinstance(assets, list) and len(assets) == 2
            and {asset["name"] for asset in assets} == set(expected), "release asset inventory changed")
    for asset in assets:
        asset_id, size, sha = expected[asset["name"]]
        require(positive(asset["id"]) and asset["id"] == asset_id and positive(asset["size"])
                and asset["url"] == f"{API}/releases/assets/{asset_id}" and asset["state"] == "uploaded"
                and asset["size"] == size and asset["digest"] == f"sha256:{sha}", "release asset changed")
    if preview_host is not None:
        body_sha = preview.verify_assets(release, expected, preview_host, require)
        return {"phase": args.phase, "release_id": release_id, "source": source, "tag": tag,
                "release_class": "preview", "receipt_sha256": args.receipt_sha256, "assets": expected,
                "host_receipt_sha256": args.host_receipt_sha256, "sign_in": preview_host["sign_in"],
                "notes_sha256": body_sha}
    return {"phase": args.phase, "release_id": release_id, "source": source, "tag": tag,
            "receipt_sha256": args.receipt_sha256, "a2_calibration_receipt_sha256": calibration,
            "a2_timing_manifest_sha256": timing,
            "a2_cpu_report_sha256": getattr(args, "a2_cpu_report_sha256", None),
            "live_collection_sha256": live, "assets": expected}


class EvidenceInput(argparse.Action):
    """Reject ambiguous evidence instead of letting the last option win."""
    def __call__(self, parser, namespace, values, option_string=None):
        if getattr(namespace, self.dest) is not None:
            parser.error(f"duplicate {option_string}")
        setattr(namespace, self.dest, values)


def publication_parser(on_cpu, *, for_preview=False):
    parser = private.EvidenceParser(prog="verify_v004_publication.py", description=__doc__, allow_abbrev=False)
    parser.add_argument("--release-version", choices=installer.RELEASE_VERSIONS, default=None,
                        action=EvidenceInput, help="expected TONE3000 release version")
    parser.add_argument("--phase", required=True, action=EvidenceInput, choices=("draft", "public"))
    parser.add_argument("--receipt", required=True, action=EvidenceInput, type=Path)
    parser.add_argument("--receipt-sha256", required=True, action=EvidenceInput)
    parser.add_argument("--release-id", required=True, action=EvidenceInput, type=int)
    parser.add_argument("--package-id", required=True, action=EvidenceInput, type=int)
    parser.add_argument("--checksum-id", required=True, action=EvidenceInput, type=int)
    parser.add_argument("--release-class", choices=("strict", "preview"), action=EvidenceInput)
    if for_preview:
        parser.add_argument("--preview-manifest", type=Path, required=True, action=EvidenceInput)
        parser.add_argument("--preview-manifest-sha256", required=True, action=EvidenceInput)
        parser.add_argument("--host-receipt", type=Path, required=True, action=EvidenceInput)
        parser.add_argument("--host-receipt-sha256", required=True, action=EvidenceInput)
        return parser
    if on_cpu:
        parser.add_argument("--a2-cpu-report", required=True, action=EvidenceInput, type=Path,
                            help="report of the A2 CPU sound check on the shipped VST3, CLAP and AU bundles")
        parser.add_argument("--a2-cpu-report-sha256", required=True, action=EvidenceInput)
        parser.add_argument("--a2-cpu-check-sha256", required=True, action=EvidenceInput,
                            help="independent SHA-256 of the check that wrote the report")
    else:
        parser.add_argument("--a2-calibration-receipt", required=True, action=EvidenceInput, type=Path)
        parser.add_argument("--a2-calibration-receipt-sha256", required=True, action=EvidenceInput,
                            help="independently approved digest of the five-format A2 staging receipt")
        parser.add_argument("--a2-calibration-provider-build", required=True, action=EvidenceInput)
        parser.add_argument("--a2-calibration-dir", required=True, action=EvidenceInput, type=Path,
                            help="absolute A2Calibration directory containing exactly the pinned records")
        parser.add_argument("--a2-timing-manifest", required=True, action=EvidenceInput, type=Path)
        parser.add_argument("--a2-timing-manifest-sha256", required=True, action=EvidenceInput,
                            help="independent SHA-256 of the approved A2 observations")
        # Keep the legacy CPU route parseable so verify() can report a clear
        # mixed-evidence failure instead of silently selecting the last route.
        parser.add_argument("--a2-cpu-report", action=EvidenceInput, type=Path)
        parser.add_argument("--a2-cpu-report-sha256", action=EvidenceInput)
        parser.add_argument("--a2-cpu-check-sha256", action=EvidenceInput)
    parser.add_argument("--live-collection", required=True, action=EvidenceInput, type=Path,
                        help="live-host collection of every required live cell")
    parser.add_argument("--live-collection-sha256", required=True, action=EvidenceInput)
    if not on_cpu:
        for tier, field in A2_COLLECTIONS:
            option = "--" + field.replace("_", "-")
            parser.add_argument(option, required=True, action=EvidenceInput, type=Path,
                                help=f"complete {tier} live collection with callback captures")
            parser.add_argument(option + "-sha256", required=True, action=EvidenceInput,
                                help=f"independently approved SHA-256 of the {tier} collection")
    return parser


def selected_route(argv):
    preliminary = private.EvidenceParser(prog="verify_v004_publication.py", add_help=False, allow_abbrev=False)
    preliminary.add_argument("--release-version", choices=installer.RELEASE_VERSIONS, default=None,
                             action=EvidenceInput)
    preliminary.add_argument("--release-class", choices=("strict", "preview"), action=EvidenceInput)
    selected = preliminary.parse_known_args(argv)[0]
    return selected.release_version or VERSION, selected.release_class or "strict"


def main(argv=None):
    release_version, policy = selected_route(argv)
    parser = publication_parser(installer.a2_on_cpu_for_version(release_version), for_preview=policy == "preview")
    try:
        args = parser.parse_args(argv)
        args.release_version = args.release_version or VERSION
        args.release_class = args.release_class or "strict"
        require((args.release_version, args.release_class) == (release_version, policy), "ambiguous release policy")
        result = verify(args)
    except RecursionError:
        sys.exit("FAIL: JSON nesting exceeds the parser limit")
    except (live_gate.EVIDENCE_ERRORS + (subprocess.SubprocessError,)) as error:
        sys.exit(f"FAIL: {publication_error(error)}")
    print(json.dumps(result, sort_keys=True))


if __name__ == "__main__":
    main()
