#!/usr/bin/env python3
"""Prepare a receipt manifest for manual live DAW verification.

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
import subprocess
import sys
import tempfile
import unicodedata
import wave
from contextlib import ExitStack, contextmanager
from xml.parsers.expat import ExpatError
from datetime import datetime, timezone
from pathlib import Path

from tone3000_bundle_hash import sha256

FORMATS = {".component": "AU", ".vst3": "VST3", ".aaxplugin": "AAX"}
HOSTS = {
    "logic": Path("/Applications/Logic Pro.app"),
    "reaper": Path("/Applications/REAPER.app"),
    "pro_tools": Path("/Applications/Pro Tools.app"),
}
# Keep staging independent of the output parent and caller-controlled TMPDIR.
STAGING_ROOT = Path("/private/tmp" if sys.platform == "darwin" else "/tmp")
RATES = (44100, 48000, 96000)
PINNED_FIXTURE_SHA256 = "dc83b0f90c0ee5032cd4147c20532296ec4e2d7a742dcf1ff57ce32134a52f80"


def bundle_version(app: Path) -> dict:
    info = app / "Contents/Info.plist"
    try:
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
        data = path.read_bytes()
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
    path = path.resolve()
    missing = []
    while True:
        try:
            identity = path.stat()
            return (identity.st_dev, identity.st_ino, *reversed(missing))
        except FileNotFoundError:
            missing.append(unicodedata.normalize("NFD", path.name).casefold())
            path = path.parent


def check_output(parser, output, inputs):
    if os.path.lexists(output):
        parser.error("--output must be a new file")
    input_keys = tuple((root, path_key(root)) for root in inputs)
    fingerprints = ((inputs[0], sha256(inputs[0])),)
    protected = {key for _, key in input_keys}
    destination = path_key(output)
    if any(destination[:len(root)] == root for root in protected):
        parser.error("--output must not change an input")
    if any(path_key(p) in protected for p in (STAGING_ROOT, *STAGING_ROOT.parents)):
        parser.error("cannot stage a receipt inside an input")
    return protected, input_keys, fingerprints


def publish_new(source, destination):
    """Move a complete file or subtree to a new absolute name on the same volume."""
    libc = ctypes.CDLL(None, use_errno=True)
    if sys.platform == "darwin" and hasattr(libc, "renameatx_np"):
        # sys/fcntl.h and sys/stdio.h: AT_FDCWD, RENAME_EXCL | RENAME_NOFOLLOW_ANY.
        rename, cwd, flags = libc.renameatx_np, -2, 0x04 | 0x10
    elif sys.platform == "linux" and hasattr(libc, "renameat2"):
        # Linux has RENAME_NOREPLACE but no rename-time NOFOLLOW_ANY.
        rename, cwd, flags = libc.renameat2, -100, 1
    else:
        raise OSError("exclusive rename unavailable")
    if rename(cwd, os.fsencode(source), cwd, os.fsencode(destination), flags):
        error = ctypes.get_errno()
        raise OSError(error, os.strerror(error), str(destination))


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

    def verify_chain():
        for directory, name, initial in chain:
            current = os.stat(name, dir_fd=directory, follow_symlinks=False)
            if not os.path.samestat(current, initial):
                raise ValueError("output directory changed during inventory or publication")

    def verify_inputs():
        for input_path, initial in input_keys:
            if path_key(input_path) != initial:
                raise ValueError("input path changed during inventory or publication")
        for input_path, initial in fingerprints:
            if sha256(input_path) != initial:
                raise ValueError("input fingerprint changed during inventory or publication")

    @contextmanager
    def create():
        # Only the private stage is cleaned up. A destination name can be
        # replaced at any time, including between the final checks and publish.
        with tempfile.TemporaryDirectory(dir=STAGING_ROOT) as scratch:
            staged = Path(scratch)
            for part in path.parent.relative_to(destination.parent).parts:
                staged /= part
                os.mkdir(staged, mode=0o700)
            fd = os.open(staged / path.name, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW,
                         0o600)
            stack.callback(os.close, fd)
            with os.fdopen(fd, "w", encoding="utf-8", closefd=False) as target:
                yield target
            verify_chain()
            verify_inputs()
            publish_new(Path(scratch) / destination.name, destination)
            verify_chain()
            verify_inputs()
            leaf = path.lstat()
            if not os.path.samestat(os.fstat(fd), leaf) or leaf.st_nlink != 1:
                raise ValueError("output file changed during inventory")

    return create


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--plugin", type=Path, required=True, help="exact shipped plug-in bundle")
    parser.add_argument("--fixture", type=Path, required=True, help="pinned stereo WAV fixture")
    parser.add_argument("--output", type=Path, required=True,
                        help="new file on the same volume as fixed staging (/private/tmp on macOS). "
                             "Cross-volume output is rejected")
    parser.add_argument("--source-commit", default=None)
    parser.add_argument("--pulp-version", default=None)
    parser.add_argument("--vellum-version", default=None)
    parser.add_argument("--logic-path", type=Path, default=HOSTS["logic"])
    parser.add_argument("--reaper-path", type=Path, default=HOSTS["reaper"])
    parser.add_argument("--pro-tools-path", type=Path, default=HOSTS["pro_tools"])
    args = parser.parse_args()
    fmt = FORMATS.get(args.plugin.suffix.lower())
    if not fmt or args.plugin.is_symlink() or not args.plugin.is_dir():
        parser.error("--plugin must be an AU, VST3 or AAX directory bundle")
    inputs = (args.plugin, args.fixture, args.logic_path, args.reaper_path, args.pro_tools_path)
    with ExitStack() as stack:
        try:
            protected, input_keys, fingerprints = check_output(parser, args.output, inputs)
            create_output = pin_output_parent(args.output, protected, input_keys, fingerprints, stack)
        except (OSError, ValueError, RuntimeError) as error:
            parser.error(f"invalid --output path: {error}")
        text = json.dumps(inventory(args, fmt), indent=2)
        try:
            with create_output() as target:
                print(text, file=target)
        except (OSError, ValueError) as error:
            parser.error(f"cannot create --output file: {error}")
    print(text)
    return 0


def inventory(args, fmt):
    fixture = validate_fixture(args.fixture)
    formats = [{"host": "logic", "format": "AU", "rates_hz": list(RATES)},
               {"host": "reaper", "format": "VST3", "rates_hz": list(RATES)},
               {"host": "pro_tools", "format": "AAX", "rates_hz": list(RATES)}]
    manifest = {
        "created_utc": datetime.now(timezone.utc).isoformat(),
        "status": "prepared_only",
        "claims": {"live_host_verification": False, "realtime_a2": False},
        "limitations": [
            "This manifest records inventory and a test matrix only. It does not launch a host or verify audio.",
            "The plug-in bundle is fingerprinted before inventory and rechecked before and after publication.",
            "Concurrent changes after the final check cannot be excluded. A failed race can leave a receipt in the originally opened output directory.",
        ],
        "hosts": {"logic": bundle_version(args.logic_path), "reaper": bundle_version(args.reaper_path),
                  "pro_tools": bundle_version(args.pro_tools_path)},
        "plugin": {"path": str(args.plugin), "exists": True, "format": fmt, "sha256": sha256(args.plugin)},
        "fixture": {"path": str(args.fixture), **fixture},
        "provenance": {"source_commit": args.source_commit, "pulp_version": args.pulp_version,
                        "vellum_version": args.vellum_version,
                        "codesign_identity": codesign_identity(args.plugin)},
        "matrix": {
            "sample_rates_hz": list(RATES),
            "instances": [1, 4],
            "host_formats": formats,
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
    return manifest


if __name__ == "__main__":
    raise SystemExit(main())
