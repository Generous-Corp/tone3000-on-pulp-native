"""Stage exact real A2 records for the explicit GPU preview, without approvals.

The SDK still checks each record and host cell at preparation. This helper
only pins and copies original bytes into the per-image resource directory.
"""

import argparse
import hashlib
import json
import os
import re
from pathlib import Path

from stage_a2_calibration import (
    open_directory, open_file, parse_pin, record_digest, replacement, require,
    subdirectory, unique_object,
)

SCHEMA = "t3k.a2-preview-records.v1"
SDK_REVISION = "ea830d94af0ac49c5d88d86804153b318785a8be"
HEADER = "A2PreviewRecords.hpp"
IDENTITY = "A2PreviewIdentity.hpp"
RESOURCE = "A2Calibration"
SHA256 = re.compile(r"[a-f0-9]{64}\Z")
EXPECTED_PINS = {
    "Mac15,14-26C91-full.json": "09112e37e1c563e10d49062674f6bc0f892a4b5da6004cc8513b54bcd821e2a2",
    "Mac15,14-26C91-lite.json": "77e914ff448abc109071c4320cf223b8760527ae91d6c85b6ef8d8a9936a6ac3",
    "Mac17,7-26C62-lite.json": "5bf2258759b03e8ca4b79beb0c4fc4e4bfa5f51d0b0c59634a855c57f89c9149",
}


def read_manifest(path, expected_sha, sdk_version, provider_build):
    require(SHA256.fullmatch(expected_sha), "invalid preview manifest SHA-256")
    parent, name = os.path.split(path)
    require(parent and name not in ("", ".", ".."), "manifest needs an absolute path")
    with open_directory(parent) as directory, open_file(directory, name) as (source, _):
        data = source.read()
    require(hashlib.sha256(data).hexdigest() == expected_sha, "preview manifest SHA-256 mismatch")
    manifest = json.loads(data, object_pairs_hook=unique_object)
    require(isinstance(manifest, dict) and set(manifest) ==
            {"schema", "sdk_version", "provider_build", "records"}, "invalid preview manifest fields")
    require(manifest["schema"] == SCHEMA and manifest["sdk_version"] == sdk_version and
            manifest["provider_build"] == provider_build, "preview manifest provenance mismatch")
    records = manifest["records"]
    require(isinstance(records, list) and records, "empty preview record inventory")
    pins = {}
    for row in records:
        require(isinstance(row, dict) and set(row) == {"filename", "sha256"},
                "invalid preview record pin")
        name, digest = row["filename"], row["sha256"]
        model, build, tier = parse_pin(name, digest)
        require(name not in pins and name.lower() not in {k.lower() for k in pins},
                "duplicate preview record")
        pins[name] = digest
    require(pins == EXPECTED_PINS, "preview requires exactly the three reviewed records")
    return dict(sorted(pins.items()))


def check_source(directory, name, digest):
    with open_file(directory, name) as (source, info):
        raw = source.read()
        require(0 < info.st_size <= 64 * 1024 * 1024 and len(raw) == info.st_size and
                hashlib.sha256(raw).hexdigest() == digest, f"preview record pin mismatch: {name}")
    record = json.loads(raw, object_pairs_hook=unique_object)
    model, build, tier = parse_pin(name, digest)
    require(record.get("schema") == "pulp.gpu-a2-calibration" and
            record.get("schema_version") == 1 and record.get("synthetic") is False and
            record.get("machine") == {"hardware_model": model, "macos_build": build} and
            record.get("sdk", {}).get("revision") == SDK_REVISION and
            record["sdk"].get("modified") is False and
            record.get("gpu", {}).get("native_authenticated") is True and
            record.get("model", {}).get("kind") == tier,
            f"preview record identity mismatch: {name}")
    return raw


def header(pins):
    entries = "\n".join(f'    {{"{name}", "{digest}"}},' for name, digest in pins.items())
    return ("#pragma once\n#include <array>\n#include <string_view>\n"
            "namespace t3k {\nstruct A2PreviewRecord { std::string_view recordId, sha256; };\n"
            f"inline constexpr std::array<A2PreviewRecord, {len(pins)}> a2PreviewRecords{{{{\n"
            f"{entries}\n}}}};\n}} // namespace t3k\n").encode()


def identity_header(manifest_sha, sdk_version, provider_build):
    identity = json.dumps({"schema": SCHEMA, "manifest_sha256": manifest_sha,
                           "sdk_version": sdk_version, "provider_build": provider_build},
                          sort_keys=True, separators=(",", ":"))
    return ("#pragma once\n#define T3K_A2_PREVIEW_IDENTITY_JSON " +
            json.dumps(identity) + "\n").encode()


def inspect(directory, pins):
    require(set(os.listdir(directory)) == set(pins), "unexpected or missing preview records")
    for name, digest in pins.items():
        check_source(directory, name, digest)


def install(parent, pins, inputs):
    with subdirectory(parent, RESOURCE) as resources:
        present = set(os.listdir(resources))
        require(not present or present == set(pins), "preview inventory changed; use a clean build")
        for name, digest in pins.items():
            raw = check_source(inputs, name, digest)
            if name in present:
                check_source(resources, name, digest)
            else:
                with replacement(resources, name) as output:
                    output.write(raw)
        inspect(resources, pins)


def stage(args, pins):
    manifest_dir = os.path.dirname(args.manifest)
    with open_directory(manifest_dir) as inputs:
        with open_directory(os.path.dirname(args.output)) as parent:
            with subdirectory(parent, os.path.basename(args.output)) as output:
                install(output, pins, inputs)
                generated = {HEADER: header(pins),
                             IDENTITY: identity_header(args.manifest_sha256, args.sdk_version,
                                                       args.provider_build)}
                for name, expected in generated.items():
                    try:
                        with open_file(output, name) as (source, _):
                            require(source.read() == expected, "preview identity changed; use a clean build")
                    except FileNotFoundError:
                        with replacement(output, name) as target:
                            target.write(expected)


def audit(args, pins, populate=False):
    with open_directory(args.output) as output:
        generated = {HEADER: header(pins),
                     IDENTITY: identity_header(args.manifest_sha256, args.sdk_version,
                                               args.provider_build)}
        for name, expected in generated.items():
            with open_file(output, name) as (source, _):
                require(source.read() == expected, "preview generated header mismatch")
        with open_directory(args.output + "/" + RESOURCE) as source:
            inspect(source, pins)
            if args.bundle_contents:
                with open_directory(args.bundle_contents) as contents:
                    with subdirectory(contents, "Resources") as resources:
                        if populate:
                            install(resources, pins, source)
                        with open_directory(args.bundle_contents + "/Resources/" + RESOURCE) as bundled:
                            inspect(bundled, pins)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("mode", choices=("stage", "populate", "audit"))
    for name in ("manifest", "manifest-sha256", "sdk-version", "provider-build", "output"):
        parser.add_argument("--" + name, required=True)
    parser.add_argument("--bundle-contents")
    args = parser.parse_args()
    require(args.sdk_version == "1.333.0", "preview requires Pulp SDK 1.333.0")
    pins = read_manifest(args.manifest, args.manifest_sha256, args.sdk_version, args.provider_build)
    if args.mode == "stage":
        require(not args.bundle_contents, "stage takes no bundle")
        stage(args, pins)
    else:
        require(args.bundle_contents, "bundle path required")
        audit(args, pins, args.mode == "populate")
    for name, digest in pins.items():
        print(f"{name}:{digest}")


if __name__ == "__main__":
    main()
