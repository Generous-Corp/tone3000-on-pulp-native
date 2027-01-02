"""Reviewed SDK input bytes for the preview. No timing approvals are issued here."""
import hashlib
import json
import mmap
import os

from live_a2_evidence import read_input
from stage_a2_calibration import RESOURCE_NAME, require, unique_object
from stage_a2_timing import linked_section_bounds

PROVIDER = "vellum-sdk-0.2.16:libvellum-skia-dawn-provider-2c1717bf17ee"
SDK = "1.333.0"
# This list, independently reviewed with the release, determines the entire payload.
# A manifest supplied by a caller cannot authorize a new device or replace a record.
REVIEWED = {
    "Mac15,14-26C91-lite.json": "77e914ff448abc109071c4320cf223b8760527ae91d6c85b6ef8d8a9936a6ac3",
    "Mac15,14-26C91-full.json": "09112e37e1c563e10d49062674f6bc0f892a4b5da6004cc8513b54bcd821e2a2",
    "Mac17,7-26C62-lite.json": "5bf2258759b03e8ca4b79beb0c4fc4e4bfa5f51d0b0c59634a855c57f89c9149",
}


def manifest(args, preview):
    path = getattr(args, "preview_manifest", None)
    pin = getattr(args, "preview_manifest_sha256", None)
    if not preview:
        require(path is None and pin is None, "strict releases cannot use preview records")
        return None
    require(path is not None and pin is not None, "preview requires an independently pinned manifest")
    data = read_input(path, 64 * 1024, "preview manifest")
    require(hashlib.sha256(data).hexdigest() == pin, "preview manifest SHA-256 mismatch")
    try:
        obj = json.loads(data.decode("utf-8"), object_pairs_hook=unique_object)
    except (ValueError, RecursionError):
        raise ValueError("invalid preview manifest") from None
    require(isinstance(obj, dict) and set(obj) == {"schema", "sdk_version", "provider_build", "records"}
            and obj["schema"] == "t3k.a2-preview-records.v1" and obj["sdk_version"] == SDK
            and obj["provider_build"] == PROVIDER, "incorrect preview manifest provenance")
    records = obj["records"]
    require(isinstance(records, list) and len(records) == len(REVIEWED) > 0,
            "unexpected preview record count")
    seen = set()
    for row in records:
        require(isinstance(row, dict) and set(row) == {"filename", "sha256"}
                and isinstance(row["filename"], str) and row["filename"] in REVIEWED
                and row["filename"] not in seen and REVIEWED[row["filename"]] == row["sha256"],
                "unreviewed or duplicate preview record")
        seen.add(row["filename"])
    return dict(REVIEWED)


def read_cache(args):
    # Universal newline translation and splitlines() can hide a nonempty value.
    text = (args.build / "CMakeCache.txt").read_bytes().decode("utf-8")
    text = text.replace("\r\n", "\n")
    require(not any(char in text for char in "\r\v\f\x1c\x1d\x1e\x85\u2028\u2029"),
            "invalid CMake cache line separator")
    return text.split("\n")


def check_cache(args, *, lines=None, preview=True):
    """Exclude private builds in both classes, then check preview-only inputs."""
    if lines is None:
        lines = read_cache(args)
    entries = {}
    test_commits = []
    for line in lines:
        key = line.partition("=")[0].partition(":")[0].strip().strip('"')
        if key == "T3K_PREVIEW_TEST_COMMIT":
            test_commits.append(line)
        if not preview or not key.startswith("T3K_A2_"):
            continue
        suffix = key.removeprefix("T3K_A2_")
        if suffix.partition("_")[0] in ("PREVIEW", "CALIBRATION", "TIMING", "ADMISSION"):
            entries.setdefault(suffix, []).append(line)
    require(not test_commits or test_commits == ["T3K_PREVIEW_TEST_COMMIT:STRING="],
            "invalid distribution build setting: T3K_PREVIEW_TEST_COMMIT")
    if not preview:
        return

    expected = {
        "PREVIEW_MANIFEST": f"FILEPATH={args.preview_manifest}",
        "PREVIEW_MANIFEST_SHA256": f"STRING={args.preview_manifest_sha256}",
        "PREVIEW_PROVIDER_BUILD": f"STRING={PROVIDER}",
        "CALIBRATION_MANIFEST": "STRING=",
        "CALIBRATION_MANIFEST_SHA256": "STRING=",
        "CALIBRATION_PROVIDER_BUILD": "STRING=",
        "TIMING_MANIFEST": "STRING=",
        "TIMING_MANIFEST_SHA256": "STRING=",
        "ADMISSION_RENDERER": "BOOL=OFF",
    }
    require(entries.keys() <= expected.keys(), "unexpected A2 release setting")
    for suffix, setting in expected.items():
        key = "T3K_A2_" + suffix
        require(entries.get(suffix) == [f"{key}:{setting}"], f"invalid preview build setting: {key}")


def check_distribution_image(data):
    require(data.find(b"0.0.5 preview test") < 0, "private preview test label in executable")


def check_identity(source, manifest_sha256):
    """Check the actual linked configuration, independently of the build cache."""
    payload = dict(schema="t3k.a2-preview-records.v1", manifest_sha256=manifest_sha256,
                   sdk_version=SDK, provider_build=PROVIDER)
    expected = json.dumps(payload, sort_keys=True, separators=(",", ":")).encode("ascii") + b"\0"
    error = "missing or mismatched linked A2 preview identity"
    with mmap.mmap(source.fileno(), 0, access=mmap.ACCESS_READ) as data:
        check_distribution_image(data)
        require(data.find(b"T3K-A2-STRICT-CALIBRATION-") < 0, "compiled A2 calibration approvals in preview")
        bounds = linked_section_bounds(data, b"__t3k_a2_preview", error)
        require(bounds is not None, error)
        start, end = bounds
        require(end - start == len(expected) and data[start:end] == expected, error)
        tag = b"t3k.a2-preview-records."
        require(data.find(tag) == start + expected.index(tag) and data.find(tag, end) < 0,
                "ambiguous linked A2 preview identity")


def check_files(resources, pins):
    folder = resources / RESOURCE_NAME
    require(folder.is_dir() and not folder.is_symlink() and set(os.listdir(folder)) == set(pins),
            "preview requires exactly the reviewed record inventory")
    for name, digest in pins.items():
        raw = read_input(folder / name, 1024 * 1024, "preview record")
        require(hashlib.sha256(raw).hexdigest() == digest, "preview record SHA-256 mismatch")
