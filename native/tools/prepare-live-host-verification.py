#!/usr/bin/env python3
"""Prepare a receipt manifest for manual standalone or DAW verification.

This tool only inventories installed hosts and records the test matrix. It does
not launch a DAW, load a plug-in, or claim that any host test passed. The
plug-in bundle fingerprint and input path bindings are checked around private
staging and publication. A concurrent change after the last check cannot be
excluded, and a failed race can leave a new receipt in the originally opened
output directory for manual review.
"""
from __future__ import annotations
import argparse
import ctypes
import hashlib
import io
import json
import os
import plistlib
import re
import stat
import subprocess
import sys
import tempfile
import unicodedata
import wave
from contextlib import ExitStack, contextmanager
from xml.parsers.expat import ExpatError
from datetime import datetime, timezone
from functools import partial
from pathlib import Path

from tone3000_bundle_hash import read_regular_file, sha256

HOST_FORMATS = {
    ".app": ("standalone", "Standalone"),
    ".component": ("logic", "AU"),
    ".vst3": ("reaper", "VST3"),
    ".clap": ("reaper", "CLAP"),
    ".aaxplugin": ("pro_tools", "AAX"),
}
HOSTS = {
    "logic": Path("/Applications/Logic Pro.app"),
    "reaper": Path("/Applications/REAPER.app"),
    "pro_tools": Path("/Applications/Pro Tools.app"),
}
# Keep staging independent of the output parent and caller-controlled TMPDIR.
STAGING_ROOT = Path("/private/tmp" if sys.platform == "darwin" else "/tmp")
RATES = (44100, 48000, 96000)
PINNED_FIXTURE_SHA256 = "dc83b0f90c0ee5032cd4147c20532296ec4e2d7a742dcf1ff57ce32134a52f80"
HEX_COMMIT_LENGTHS = (40, 64)
RELEASE_VERSION = re.compile(r"^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)(?:-([0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*))?(?:\+([0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*))?$")


def exact_hex(value: str, name: str, lengths) -> str:
    if len(value) not in lengths or any(character not in "0123456789abcdef" for character in value):
        allowed = " or ".join(str(length) for length in lengths)
        raise argparse.ArgumentTypeError(f"{name} must be lowercase hexadecimal ({allowed} characters)")
    return value


def exact_sha256(value: str) -> str:
    return exact_hex(value, "archive SHA-256", (64,))


def release_version(value: str) -> str:
    match = RELEASE_VERSION.fullmatch(value)
    if not match:
        raise argparse.ArgumentTypeError("release version must use semantic version syntax, such as 1.313.0")
    for identifier in (match.group(4) or "").split("."):
        if identifier.isdigit() and len(identifier) > 1 and identifier.startswith("0"):
            raise argparse.ArgumentTypeError("numeric prerelease identifiers must not contain leading zeroes")
    return value


def exact_commit(value: str) -> str:
    return exact_hex(value, "source commit", HEX_COMMIT_LENGTHS)


def bundle_version(app: Path, *, standalone=False) -> dict:
    info = app / "Contents/Info.plist"
    try:
        if standalone:
            # The shipped app is its own host. Never follow a metadata link
            # outside the bundle whose bytes are fingerprinted.
            plist = plistlib.loads(read_regular_file(info))
        else:
            with info.open("rb") as fh:
                plist = plistlib.load(fh)
        keys = ("CFBundleIdentifier", "CFBundleShortVersionString", "CFBundleVersion")
        if not isinstance(plist, dict) or any(
            key in plist and not isinstance(plist[key], str) for key in keys
        ):
            raise ValueError("expected a dictionary with string version and identifier fields")
    except (OSError, plistlib.InvalidFileException, ValueError, ExpatError, EOFError, TypeError) as error:
        return {"present": app.exists(), "path": str(app), "error": f"Info.plist: {error}"}
    return {
        "present": True,
        "path": str(app),
        "bundle_id": plist.get("CFBundleIdentifier"),
        "version": plist.get("CFBundleShortVersionString"),
        "build": plist.get("CFBundleVersion"),
    }


def codesign_identity(path: Path) -> str | None:
    if not path.exists():
        return None
    try:
        result = subprocess.run(
            ["/usr/bin/codesign", "-dvv", str(path.resolve())],
            capture_output=True,
            text=True,
            check=False,
        )
    except OSError:
        return None
    if result.returncode == 0:
        for line in (result.stderr + "\n" + result.stdout).splitlines():
            if line.startswith("Authority="):
                return line.split("=", 1)[1]
    return None


def validate_fixture(path: Path, expected_sha256: str = PINNED_FIXTURE_SHA256) -> dict:
    result = {"present": path.is_file(), "readable": False, "sha256": None,
              "expected_sha256": expected_sha256, "valid_pinned_stereo_48k": False}
    if not result["present"]:
        result["error"] = "expected a regular WAV file"
        return result
    try:
        data = read_regular_file(path)
        result["sha256"] = hashlib.sha256(data).hexdigest()
        with wave.open(io.BytesIO(data), "rb") as audio:
            channels, rate, frames = audio.getnchannels(), audio.getframerate(), audio.getnframes()
            if len(audio.readframes(frames)) != frames * channels * audio.getsampwidth():
                raise wave.Error("truncated audio")
        result.update(readable=True, channels=channels, sample_rate_hz=rate, frames=frames,
                      valid_pinned_stereo_48k=(channels == 2 and rate == 48000 and frames > 0
                                               and result["sha256"] == expected_sha256))
    except (EOFError, OSError, wave.Error) as error:
        result["error"] = str(error)
    return result


def path_key(path):
    """Anchor missing names to an existing inode, even across macOS volume aliases."""
    # Resolve only existing components via stat. A lexical collapse of a
    # missing 'new/..' could hide a change in input availability at publish.
    path = Path.cwd() / path
    missing = []
    while True:
        try:
            identity = path.stat()
            return (identity.st_dev, identity.st_ino, *reversed(missing))
        except (FileNotFoundError, NotADirectoryError):
            if path.name in ("", "..") or path.is_symlink():
                raise ValueError(f"ambiguous missing path component: {path}")
            missing.append(unicodedata.normalize("NFD", path.name).casefold())
            path = path.parent


def fixture_fingerprint(path):
    if path.is_symlink():
        raise ValueError("--fixture must not be a symlink")
    if not path.is_file():
        return None
    try:
        return sha256(path)
    except PermissionError:
        # Inventory reports the read error. A later successful read must
        # disagree with this fingerprint, even if the inode is unchanged.
        return None


def check_output(parser, output, inputs):
    if os.path.lexists(output):
        parser.error("--output must be a new file")
    input_keys = []
    fingerprints = {}
    try:
        for option, root in inputs.items():
            if option == "--fixture" and root.is_symlink():
                parser.error("--fixture must not be a symlink")
            input_keys.append((root, path_key(root)))
        plugin_digest = partial(sha256, bundle_key=dict(input_keys)[inputs["--plugin"]])
        for option, digest in (("--plugin", plugin_digest), ("--fixture", fixture_fingerprint)):
            root = inputs[option]
            fingerprints[option] = (root, digest, digest(root))
    except (OSError, ValueError, RuntimeError) as error:
        parser.error(f"cannot inventory {option} {root}: {error}")
    protected = {key for _, key in input_keys}
    destination = path_key(output)
    if any(destination[:len(root)] == root or root[:len(destination)] == destination
           for root in protected):
        parser.error("--output must not change an input")
    if any(path_key(p) in protected for p in (STAGING_ROOT, *STAGING_ROOT.parents)):
        parser.error("cannot stage a receipt inside an input")
    return protected, input_keys, fingerprints


def publish_new(source_dir, destination_parent, destination_name):
    """Move one complete entry between pinned directories under the same name."""
    libc = ctypes.CDLL(None, use_errno=True)
    if sys.platform == "darwin" and hasattr(libc, "renameatx_np"):
        # sys/fcntl.h and sys/stdio.h: RENAME_EXCL | RENAME_NOFOLLOW_ANY.
        rename, flags = libc.renameatx_np, 0x04 | 0x10
    elif sys.platform == "linux" and hasattr(libc, "renameat2"):
        # Linux has RENAME_NOREPLACE but no rename-time NOFOLLOW_ANY.
        rename, flags = libc.renameat2, 1
    else:
        raise OSError("exclusive rename unavailable")
    name = os.fsencode(destination_name)
    if rename(source_dir, name, destination_parent, name, flags):
        error = ctypes.get_errno()
        raise OSError(error, os.strerror(error), str(destination_name))


@contextmanager
def private_stage():
    """Remove only our own entries, never traverse a replacement directory."""
    with ExitStack() as stack:
        scratch = tempfile.mkdtemp(dir=STAGING_ROOT)
        root = os.open(scratch, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
        stack.callback(os.close, root)
        identity = os.fstat(root)
        entries = []

        def still_ours(directory, name, expected):
            try:
                current = os.stat(name, dir_fd=directory, follow_symlinks=False)
            except FileNotFoundError:
                return False
            return os.path.samestat(current, expected)

        try:
            yield root, entries, stack
        finally:
            # After a successful rename the first entry is gone. Deeper
            # descriptors then refer to published files, which we leave alone.
            if all(still_ours(*entry) for entry in entries):
                for directory, name, expected in reversed(entries):
                    if not still_ours(directory, name, expected):
                        break
                    remove = os.rmdir if stat.S_ISDIR(expected.st_mode) else os.unlink
                    remove(name, dir_fd=directory)
            if still_ours(None, scratch, identity):
                os.rmdir(scratch)


def pin_output_parent(output, protected, input_keys, fingerprints, stack):
    """Pin existing direct directories across inventory without creating anything."""
    path = output.absolute()
    if path.name in ("", ".."):
        raise ValueError("expected an output filename")
    # macOS exposes /private/var and /private/tmp through system aliases.
    if sys.platform == "darwin" and path.parts[1] in ("var", "tmp"):
        path = Path("/private", *path.parts[1:])
    flags = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW
    parent = os.open(path.anchor, flags)
    stack.callback(os.close, parent)
    chain = []
    destination = path
    parts = path.parent.parts[1:]
    for index, part in enumerate(parts):
        try:
            child = os.open(part, flags, dir_fd=parent)
        except FileNotFoundError:
            # Existing directories can be traversed via '..'. Never invent
            # a missing ancestor only to back out of it later.
            if ".." in parts[index:]:
                raise
            destination = Path(path.anchor, *parts[:index + 1])
            break
        stack.callback(os.close, child)
        identity = os.fstat(child)
        if (identity.st_dev, identity.st_ino) in protected:
            raise ValueError("output directory overlaps an input")
        chain.append((parent, part, identity))
        parent = child

    def verify_chain(created=()):
        for directory, name, initial in reversed([*chain, *created]):
            current = os.stat(name, dir_fd=directory, follow_symlinks=False)
            if not os.path.samestat(current, initial):
                raise ValueError("output directory changed during inventory or publication")

    # Bind each staged directory's inode to its original missing path key.
    created_parents = {}

    def verify_inputs(allow_created_parent=False):
        for input_path, initial in input_keys:
            current = path_key(input_path)
            if allow_created_parent and len(current) > 2 and not os.path.lexists(input_path):
                prefix = created_parents.get(current[:2])
                if prefix is not None:
                    current = (*prefix, *current[2:])
            if current != initial:
                raise ValueError("input path changed during inventory or publication")
        for input_path, digest, initial in fingerprints.values():
            current = digest(input_path)
            if current != initial:
                raise ValueError("input fingerprint changed during inventory or publication")

    def verify_output(relative_parts, staged_fd, expected_bytes):
        directory = parent
        created = []
        with ExitStack() as published:
            # Check the whole chain even if the deepest shared inode survived.
            expected_parents = tuple(created_parents)
            for index, part in enumerate(relative_parts[:-1]):
                child = os.open(
                    part, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW, dir_fd=directory
                )
                published.callback(os.close, child)
                entry = os.fstat(child)
                if (entry.st_dev, entry.st_ino) != expected_parents[index]:
                    raise ValueError("published output directory changed")
                created.append((directory, part, entry))
                directory = child
            # The staged descriptor survives the rename. Never open a replacement
            # leaf, which could even be a FIFO. Bound readback to one extra byte.
            entry = os.fstat(staged_fd)
            if not stat.S_ISREG(entry.st_mode) or entry.st_size != len(expected_bytes) or \
                    os.pread(staged_fd, len(expected_bytes) + 1, 0) != expected_bytes:
                raise ValueError("published output differs from the serialized manifest")
            current = os.stat(relative_parts[-1], dir_fd=directory, follow_symlinks=False)
            if (not os.path.samestat(entry, current) or current.st_nlink != 1
                    or current.st_size != len(expected_bytes)):
                raise ValueError("output file changed during inventory")
            # Keep all descriptors open through the final walk, including
            # the subtree that was missing when the destination was pinned.
            verify_chain(created)
            if not os.path.samestat(entry, os.stat(path, follow_symlinks=False)):
                raise ValueError("published output path changed")

    @contextmanager
    def create(expected_bytes):
        # Only the private stage is cleaned up. A destination name can be
        # replaced at any time, including between the final checks and publish.
        verify_chain()
        verify_inputs()
        with private_stage() as (scratch, entries, stage_stack):
            staged = scratch
            anchor = os.fstat(parent)
            prefix = (anchor.st_dev, anchor.st_ino)
            for part in path.parent.relative_to(destination.parent).parts:
                os.mkdir(part, mode=0o700, dir_fd=staged)
                child = os.open(part, flags, dir_fd=staged)
                stage_stack.callback(os.close, child)
                prefix = (*prefix, unicodedata.normalize("NFD", part).casefold())
                entry = os.fstat(child)
                entries.append((staged, part, entry))
                staged = child
                created_parents[entry.st_dev, entry.st_ino] = prefix
            fd = os.open(path.name, os.O_RDWR | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW,
                         0o600, dir_fd=staged)
            stage_stack.callback(os.close, fd)
            entries.append((staged, path.name, os.fstat(fd)))
            with os.fdopen(fd, "w", encoding="utf-8", closefd=False) as target:
                yield target
            os.lseek(fd, 0, os.SEEK_SET)
            if os.read(fd, len(expected_bytes) + 1) != expected_bytes:
                raise ValueError("staged output differs from the serialized manifest")
            verify_chain()
            verify_inputs()
            # Re-hashing the bundle can take longer than the rename.
            # Recheck the caller's binding after each fingerprint pass.
            verify_chain(entries)
            publish_new(scratch, parent, destination.name)
            verify_chain()
            verify_inputs(allow_created_parent=True)
            relative = path.relative_to(destination.parent).parts
            verify_output(relative, fd, expected_bytes)

    return create


def main() -> int:
    parser = argparse.ArgumentParser(allow_abbrev=False)
    parser.add_argument("--plugin", type=Path, required=True, help="exact shipped app or plug-in bundle")
    parser.add_argument("--fixture", type=Path, required=True, help="pinned stereo WAV fixture")
    parser.add_argument("--output", type=Path, required=True,
                        help="new file on the same volume as fixed staging (/private/tmp on macOS). "
                             "Cross-volume output is rejected")
    parser.add_argument("--source-commit", required=True, type=exact_commit)
    parser.add_argument("--pulp-version", required=True, type=release_version)
    parser.add_argument("--pulp-source-commit", required=True, type=exact_commit)
    parser.add_argument("--pulp-sdk-archive-sha256", required=True, type=exact_sha256)
    parser.add_argument("--vellum-version", required=True, type=release_version)
    parser.add_argument("--vellum-archive-sha256", required=True, type=exact_sha256)
    parser.add_argument("--logic-path", type=Path, default=HOSTS["logic"])
    parser.add_argument("--reaper-path", type=Path, default=HOSTS["reaper"])
    parser.add_argument("--pro-tools-path", type=Path, default=HOSTS["pro_tools"])
    args = parser.parse_args()
    selection = HOST_FORMATS.get(args.plugin.suffix.lower())
    if not selection or args.plugin.is_symlink() or not args.plugin.is_dir():
        parser.error("--plugin must be a Standalone, AU, VST3, CLAP or AAX directory bundle")
    _, fmt = selection
    inputs = {"--plugin": args.plugin, "--fixture": args.fixture, "--logic-path": args.logic_path,
              "--reaper-path": args.reaper_path, "--pro-tools-path": args.pro_tools_path}
    with ExitStack() as stack:
        try:
            protected, input_keys, fingerprints = check_output(parser, args.output, inputs)
            create_output = pin_output_parent(args.output, protected, input_keys, fingerprints, stack)
        except (OSError, ValueError, RuntimeError) as error:
            parser.error(f"invalid --output path: {error}")
        try:
            text = json.dumps(inventory(args, fmt, fingerprints), indent=2)
        except (OSError, ValueError, RuntimeError) as error:
            parser.error(f"cannot inventory inputs: {error}")
        expected_bytes = (text + "\n").encode("utf-8")
        try:
            with create_output(expected_bytes) as target:
                target.write(text)
                target.write("\n")
        except (OSError, ValueError, RuntimeError) as error:
            parser.error(f"cannot create --output file: {error}. If the output directory moved, "
                         "check the plug-in bundle for a misplaced receipt before use.")
    print(text)
    return 0


def inventory(args, fmt, fingerprints):
    fixture = validate_fixture(args.fixture)
    initial = {option: value for option, (_, _, value) in fingerprints.items()}
    if fixture["sha256"] != initial["--fixture"]:
        raise ValueError("fixture fingerprint changed during inventory")
    formats = [{"host": host, "format": name, "rates_hz": list(RATES)}
               for host, name in HOST_FORMATS.values()]
    hosts = {"logic": bundle_version(args.logic_path), "reaper": bundle_version(args.reaper_path),
             "pro_tools": bundle_version(args.pro_tools_path)}
    if fmt == "Standalone":
        hosts["standalone"] = bundle_version(args.plugin, standalone=True)
    manifest = {
        "created_utc": datetime.now(timezone.utc).isoformat(),
        "status": "prepared_only",
        "claims": {"live_host_verification": False, "realtime_a2": False},
        "limitations": [
            "This manifest records inventory and a test matrix only. It does not launch a host or verify audio.",
            "The app or plug-in bundle and any readable regular fixture are fingerprinted before inventory and rechecked before and after publication.",
            "Concurrent changes after the final check cannot be excluded. Descriptor-relative publication keeps a failed race in the originally opened output directory.",
        ],
        "hosts": hosts,
        "plugin": {"path": str(args.plugin), "exists": True, "format": fmt, "sha256": initial["--plugin"]},
        "fixture": {"path": str(args.fixture), **fixture},
        "provenance": {"source_commit": args.source_commit, "pulp_version": args.pulp_version,
                        "pulp_source_commit": args.pulp_source_commit,
                        "pulp_sdk_archive_sha256": args.pulp_sdk_archive_sha256,
                        "vellum_version": args.vellum_version,
                        "vellum_archive_sha256": args.vellum_archive_sha256,
                        "codesign_identity": codesign_identity(args.plugin)},
        "matrix": {
            "sample_rates_hz": list(RATES),
            "instances": [1, 4],
            "host_formats": formats,
            "block_sizes": [32, 64, 128],
            "required_receipts": [
                "host_version_and_build", "plugin_format_and_path", "plugin_process_identity",
                "plugin_bundle_sha256", "loaded_module_identity", "loaded_module_sha256",
                "fixture_sha256", "load_result", "audio_render_result", "receipt_timestamp_utc",
                "sample_rate", "block_size", "instance_count", "grouped_instance_membership_and_sequence",
                "catalog_auth_persisted", "explicit_logout", "GPU_or_CPU_path", "rendered_output_sha256",
                "gpu_status_message", "cpu_fallback_result", "fallback_eligibility_and_reason",
                "grouped_deadline_and_fallback", "impulse_latency_frames", "full_tail_completed",
                "state_restore_after_restart", "no_dialog_or_error", "editor_open_and_close",
                "editor_rendering_separate_from_audio", "fresh_host_restart", "model_changes",
                "sdk_pulp_vellum_archive_digests",
            ],
        },
    }
    return manifest


if __name__ == "__main__":
    raise SystemExit(main())
