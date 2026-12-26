#!/usr/bin/env python3
"""Prepare a receipt manifest for manual live DAW verification.

This tool only inventories installed hosts and records the test matrix. It does
not launch a DAW, load a plug-in, or claim that any host test passed.
"""
from __future__ import annotations
import argparse
import hashlib
import io
import json
import os
import plistlib
import subprocess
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


def check_output(parser, output, inputs):
    # Exclusive creation also rejects hard links and dangling symlinks.
    if os.path.lexists(output):
        parser.error("--output must be a new file")
    for root in inputs:
        for parent in output.absolute().parents:
            if parent == root.absolute() or (parent.exists() and root.exists() and parent.samefile(root)):
                parser.error("--output must be outside the input trees")
        real = output.resolve()
        if root.resolve() == real or root.resolve() in real.parents:
            parser.error("--output must not change an input")


def pin_output_parent(output, inputs, stack):
    """Keep every output directory open across inventory, without following links."""
    path = output.absolute()
    if path.name in ("", ".."):
        raise ValueError("expected an output filename")
    # macOS exposes /private/var and /private/tmp through system aliases.
    if os.uname().sysname == "Darwin" and path.parts[1] in ("var", "tmp"):
        path = Path("/private", *path.parts[1:])
    protected = []
    for root in inputs:
        try:
            protected.append(root.stat())
        except FileNotFoundError:
            continue
    flags = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW
    parent = os.open(path.anchor, flags)
    stack.callback(os.close, parent)
    chain = []
    parts = path.parent.parts[1:]
    for index, part in enumerate(parts):
        try:
            child = os.open(part, flags, dir_fd=parent)
        except FileNotFoundError:
            # Existing directories can be traversed via '..'. Never invent
            # a missing ancestor only to back out of it later.
            if ".." in parts[index:]:
                raise
            os.mkdir(part, mode=0o700, dir_fd=parent)
            child = os.open(part, flags, dir_fd=parent)
        stack.callback(os.close, child)
        identity = os.fstat(child)
        if any(os.path.samestat(identity, root) for root in protected):
            raise ValueError("output directory overlaps an input")
        chain.append((parent, part, identity))
        parent = child

    def verify_chain():
        for directory, name, initial in chain:
            current = os.stat(name, dir_fd=directory, follow_symlinks=False)
            if not os.path.samestat(current, initial):
                raise ValueError("output directory changed during inventory")

    @contextmanager
    def create():
        verify_chain()
        fd = os.open(path.name, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW,
                     0o600, dir_fd=parent)
        try:
            initial = os.fstat(fd)

            def verify_destination():
                verify_chain()
                leaf = os.stat(path.name, dir_fd=parent, follow_symlinks=False)
                if not os.path.samestat(initial, leaf) or leaf.st_nlink != 1:
                    raise ValueError("output file changed during inventory")

            try:
                verify_destination()
                with os.fdopen(fd, "w", encoding="utf-8", closefd=False) as target:
                    yield target
                verify_destination()
            except BaseException:
                # Keep the descriptor open during cleanup to prevent inode
                # reuse, and leave any replacement at this name untouched.
                try:
                    current = os.stat(path.name, dir_fd=parent, follow_symlinks=False)
                    if os.path.samestat(initial, current):
                        os.unlink(path.name, dir_fd=parent)
                except FileNotFoundError:
                    pass
                raise
        finally:
            os.close(fd)

    return create


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--plugin", type=Path, required=True, help="exact shipped plug-in bundle")
    parser.add_argument("--fixture", type=Path, required=True, help="pinned stereo WAV fixture")
    parser.add_argument("--output", type=Path, required=True)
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
            check_output(parser, args.output, inputs)
            create_output = pin_output_parent(args.output, inputs, stack)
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
