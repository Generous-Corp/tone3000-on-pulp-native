"""Check TONE3000 source and release SDK inputs before a governed macOS build."""

import argparse
import hashlib
import json
import stat
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path
from typing import NamedTuple

# A CLI preflight must not create ignored __pycache__ files in the checkout it verifies.
if __name__ == "__main__":
    sys.dont_write_bytecode = True

import a2_sdk_stamps
import validate_v004 as gate
from validate_v004 import require

SOURCE = Path(__file__).resolve().parents[2]
PLATFORM = "darwin-arm64"


class VerifiedSDK(NamedTuple):
    sdk_hash: str
    vellum_hash: str
    provider_name: str
    provider_bytes: bytes
    runtime_pins: dict


def read_record(path):
    return parse_record(path.read_bytes(), path)


def parse_record(data, path):
    record = json.loads(data, object_pairs_hook=gate.unique_fields)
    require(isinstance(record, dict), f"expected a JSON object: {path}")
    json.dumps(record, allow_nan=False)  # Reject NaN, infinities and numeric overflow.
    return record


def verify_sources(args):
    for root, commit in ((SOURCE, args.source), (args.pulp_source, args.pulp)):
        top = gate.run("git", "-C", root, "rev-parse", "--show-toplevel").rstrip("\n")
        require(root.samefile(top) and not root.is_symlink(), f"expected checkout root: {root}")
        require(gate.run("git", "-C", root, "rev-parse", "HEAD").strip() == commit
                and not gate.run("git", "-C", root, "--no-optional-locks", "status", "--porcelain",
                                 "--ignored=matching", "--untracked-files=normal", "--ignore-submodules=none"),
                f"source must be clean at {commit}: {root}")
        # Status can skip edits to assume-unchanged (lowercase) and skip-worktree (S) paths.
        index = gate.run("git", "-C", root, "ls-files", "-v", "-z")
        require(index and all(entry.startswith("H ") for entry in index.split("\0") if entry),
                f"expected an ordinary full index with no hidden files: {root}")
    tag = f"refs/tags/v{args.sdk}^{{commit}}"
    require(gate.run("git", "-C", args.pulp_source, "rev-parse", "--verify", tag).strip() == args.pulp,
            "Pulp source is not the release tag")


def verify_sdk_tree(prefix, archive):
    """Compare the build prefix to the approved tar without extracting or following links."""
    prefix = prefix.resolve(strict=True)
    disk = {"pulp-sdk/" + path.relative_to(prefix).as_posix(): path for path in prefix.rglob("*")}
    require(disk, "empty Pulp SDK prefix")
    disk["pulp-sdk"] = prefix
    gpu_library = None
    pins = None
    with tarfile.open(fileobj=archive, mode="r|gz") as stream:
        for member in stream:
            # tarfile already strips the slash on directory names. Pop each entry only once.
            path = disk.pop(member.name, None)
            require(path is not None, f"duplicate or missing SDK member: {member.name}")
            require(stat.S_IMODE(path.lstat().st_mode) == member.mode,
                    f"unexpected SDK mode: {member.name}")
            if member.isdir():
                require(path.is_dir() and not path.is_symlink(), f"wrong SDK directory: {member.name}")
            else:
                require(member.isfile() and path.is_file() and not path.is_symlink()
                        and path.stat().st_nlink == 1 and path.stat().st_size == member.size,
                        f"invalid SDK file: {member.name}")
                is_gpu = member.name == "pulp-sdk/lib/libpulp-gpu-audio.a"
                is_pins = member.name == "pulp-sdk/share/pulp/runtime-pins.json"
                if is_gpu:
                    gpu_library = hashlib.sha256()
                if is_pins:
                    require(member.size <= 1024 * 1024, "oversized SDK runtime pins")
                    pins = bytearray()
                with stream.extractfile(member) as src, path.open("rb") as dst:
                    for block in iter(lambda: src.read(1024 * 1024), b""):
                        if is_gpu:
                            gpu_library.update(block)
                        if is_pins:
                            pins.extend(block)
                        require(dst.read(len(block)) == block, f"changed SDK file: {member.name}")
    require(not disk, f"extra SDK files: {sorted(disk)[:3]}")
    require(pins is not None, "missing SDK runtime pins")
    return (gpu_library.hexdigest() if gpu_library else None,
            parse_record(pins, "archived share/pulp/runtime-pins.json"))


def verify_sdk_release(args, vellum_hash, pins):
    prefix = args.sdk_prefix
    marker_path = prefix / "sdk-provenance.json"
    require(marker_path.is_file() and not marker_path.is_symlink(), "expected regular SDK provenance")
    marker = read_record(marker_path)
    # The general Pulp verifier accepts older records without all three development flags.
    # This release requires explicit, typed evidence that all three features are off.
    require(marker.get("kind") == "release"
            and marker.get("distribution_eligible") is True and marker.get("source_git_dirty") is False
            and marker.get("source_git_sha") == args.pulp and marker.get("sdk_version") == args.sdk
            and marker.get("ui_from_vellum") is True and marker.get("platform") == PLATFORM
            and marker.get("profile") == "official-release" and marker.get("build_profile") == "release"
            and isinstance(marker.get("features"), dict)
            and all(marker["features"].get(key) is False for key in ("audio_probes", "bridge_exec", "tracing")),
            "expected an official release SDK with verified Vellum UI")
    require(marker.get("archive_sha256") is None or marker["archive_sha256"] == args.sdk_archive_sha256,
            "SDK marker archive digest conflicts with the verified Pulp archive")
    gate.run(sys.executable, "-B", args.pulp_source / "tools/scripts/sdk_provenance.py", "verify",
             "--prefix", prefix, "--platform", PLATFORM, "--source-sha", args.pulp)
    # The tagged verifier authenticates the capability receipt against the
    # installed config and GPU archive. It also accepts CPU-only and older SDKs.
    gpu = marker.get("gpu_audio")
    require(isinstance(gpu, dict) and gpu.get("schema") == "pulp.sdk-gpu-audio-capabilities.v1"
            and isinstance(gpu.get("capabilities"), dict)
            and gpu["capabilities"].get("shared_provider") is True,
            "expected a verified shared GPU provider in the release SDK")
    locked = read_record(args.pulp_source / "pulp.lock")["vellum"]
    sdk = locked["sdk"][PLATFORM]
    root = prefix / "share/pulp/vellum-sdk"
    version = root / args.vellum_version
    record = version / "pulp-vellum-provenance.json"
    require(all(path.is_dir() and not path.is_symlink()
                for path in (prefix, prefix / "share", prefix / "share/pulp", root, version))
            and list(root.iterdir()) == [version] and record.is_file() and not record.is_symlink(),
            "expected one regular Vellum version directory and record")
    bundled = read_record(record)
    require(bundled["schema"] == "pulp.vellum-sdk-provenance.v1"
            and bundled["source"] == "pinned-release" and bundled["verified"] is True
            and bundled.get("bundled") == "."
            and bundled["tag"] == bundled.get("lock_tag") == locked["tag"] == f"v{args.vellum_version}"
            and bundled["version"] == args.vellum_version
            and gate.HEX64.fullmatch(bundled["manifest_sha256"])
            and bundled["manifest_sha256"] == bundled.get("lock_sdk_manifest_digest") == sdk["manifest_digest"]
            and bundled["archive_sha256"] == bundled.get("lock_sdk_digest") == sdk["digest"] == vellum_hash,
            "Vellum archive does not match the Pulp release lock and bundled record")
    pulp = pins.get("pulp")
    require(isinstance(pulp, dict) and pulp.get("sdk_version") == args.sdk and pulp.get("source_git_sha") == args.pulp
            and pulp.get("source_git_dirty") is False and pulp.get("build_type") == "Release",
            "runtime pins differ from approved Pulp release")


def sdk_identity(prefix):
    entries = gate.expansion_identity(prefix)
    # Pin the containing directory by device and inode. Sibling logs and builds
    # can change its other fields without touching the verified SDK tree.
    entries[prefix.parent] = entries[prefix.parent][:2]
    return entries


def verify(args, *, diagnostic_only=False):
    with tempfile.TemporaryFile() as snapshot:
        sdk_hash, vellum_hash, (name, image) = gate.verify_archives(
            args, snapshot, release=not diagnostic_only)
        gate.provider_digest(image)
        require(not gate.FORBIDDEN.search(image), "forbidden marker in the Vellum provider")
        verify_sources(args)
        prefix = args.sdk_prefix
        require(prefix.is_dir() and not prefix.is_symlink(), "expected a regular Pulp SDK prefix")
        before = sdk_identity(prefix)
        snapshot.seek(0)
        library_sha256, pins = verify_sdk_tree(prefix, snapshot)
        verify_sdk_release(args, vellum_hash, pins)
        sdk = prefix / "share/pulp/vellum-sdk" / args.vellum_version / "sdk/lib"
        require((sdk / name).read_bytes() == image, "Pulp SDK provider differs from Vellum archive")
        # Only exact historical pins predate the stamp requirement. Diagnostic
        # inspection of an approved release still checks both symbols.
        historical = diagnostic_only and gate.ReleaseSDK(
            args.sdk, args.pulp, sdk_hash, args.vellum_version, vellum_hash) in gate.DIAGNOSTIC_SDKS
        if not historical:
            dawn = pins.get("dawn")
            require(isinstance(dawn, dict) and isinstance(dawn.get("commit"), str),
                    "expected runtime pins with dawn.commit")
            require(library_sha256, "GPU audio library missing from verified SDK archive")
            a2_sdk_stamps.verify_archive(prefix / "lib/libpulp-gpu-audio.a", args.pulp, dawn["commit"],
                                         expected_sha256=library_sha256)
        # The tagged verifier uses paths. Recheck against the frozen archive
        # and reject replaced or edited-then-restored entries, even with identical bytes.
        snapshot.seek(0)
        verify_sdk_tree(prefix, snapshot)
        verify_sources(args)
        require(before == sdk_identity(prefix), "SDK prefix changed during verification")
    return VerifiedSDK(sdk_hash, vellum_hash, name, image, pins)


def add_sdk_arguments(parser):
    gate.add_provenance_arguments(parser)
    parser.add_argument("--sdk-prefix", type=Path, required=True, help="unaltered extracted SDK prefix")
    parser.add_argument("--pulp-source", type=Path, required=True, help="clean tagged checkout of Pulp")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    add_sdk_arguments(parser)
    parser.add_argument("--release-version", choices=gate.RELEASE_VERSIONS, default=gate.VERSION,
                        help="installer release whose SDK pin to verify")
    parser.add_argument("--diagnostic-only", action="store_true",
                        help="inspect without release authority (historical SDKs only for v0.0.4)")
    args = parser.parse_args(argv)
    try:
        verify(args, diagnostic_only=args.diagnostic_only)
    except (OSError, ValueError, KeyError, TypeError, tarfile.TarError, EOFError,
            subprocess.CalledProcessError) as error:
        sys.exit(f"FAIL: {error}")
    if args.diagnostic_only:
        print("Internal SDK inspection only. No release authority.")
    else:
        print("PASS: release SDK inputs and source checkouts")


if __name__ == "__main__":
    main()
