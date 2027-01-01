"""Bound the retained evidence before opening it. Diagnostics use fixed roles."""
import argparse
import json
from pathlib import Path
import stat
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "native" / "tools"))
try:
    from tone3000_bundle_hash import read_regular_file
finally:
    sys.path.pop(0)

# 588 callbacks at 44.1 kHz, 512 otherwise. Allow room for indented JSON
# without admitting an arbitrarily padded observation or trace.
KIB = 1024
MIB = 1024 * KIB
JSON_LIMIT = 4 * MIB
REPLAY_LIMIT = 64 * KIB
RAW_LIMIT = 2 * MIB
PCM_LIMIT = 588 * 128 * 2 * 4
QUAD_ROWS_LIMIT = 2 * MIB
SOURCE_LIMIT = 4 * MIB
DERIVED_LIMIT = 16 * MIB
CODE_LIMIT = 128 * KIB


def json_text(data: bytes) -> str:
    """Preserve JSON encoding detection without the byte parser's surrogatepass."""
    try:
        return data.decode(json.detect_encoding(data), errors="strict")
    except UnicodeError:
        raise ValueError("invalid JSON encoding") from None


class EvidenceParser(argparse.ArgumentParser):
    """Argparse diagnostics can include the value, even for invalid numeric IDs."""

    def error(self, message):
        # Usage lists only declared options. Preserve the fixed duplicate-version diagnostic.
        reason = "duplicate --release-version" if message == "duplicate --release-version" else "invalid evidence arguments"
        super().error(reason)


def physical(path, role):
    if not path.is_absolute() or ".." in path.parts:
        raise ValueError(f"expected a physical {role} path")
    try:
        if path.resolve(strict=True) != path:
            raise ValueError
    except (ValueError, RuntimeError, OSError):
        raise ValueError(f"expected a physical {role} path") from None
    return path


def bounded(path, limit, role, *, reader=read_regular_file, absolute=True):
    if absolute:
        physical(path, role)
    try:
        entry = path.lstat()
    except (OSError, ValueError):
        raise ValueError(f"unavailable {role}") from None
    if not stat.S_ISREG(entry.st_mode) or entry.st_nlink != 1:
        raise ValueError(f"expected a single-link regular file for {role}")
    if not 0 <= entry.st_size <= limit:
        raise ValueError(f"{role} exceeds size limit")
    try:
        # The descriptor walk checks every component with O_NOFOLLOW, matches
        # the bounded stat, and reads at most that size plus one overflow byte.
        return reader(path, entry)
    except (OSError, ValueError):
        raise ValueError(f"cannot read stable {role} bytes") from None


def read_input(path, limit, role):
    """CLI inputs can be relative. The descriptor reader checks stat, limit and exact length."""
    try:
        return bounded(path, limit, role, absolute=False)
    except ValueError:
        raise ValueError(f"{role} is too large or changed while reading") from None
