"""Deterministic SHA-256 for a regular file or a macOS bundle tree."""

import hashlib
import os
import stat
from pathlib import Path


def _entries(root):
    # Do not silently omit directories that cannot be enumerated.
    for path in root.iterdir():
        yield path
        if stat.S_ISDIR(path.lstat().st_mode):
            yield from _entries(path)


def sha256(path: Path) -> str:
    """Hash file bytes, or sorted relative names, kinds, modes and payloads.

    Names and payloads use unsigned 64-bit big-endian byte counts. The kind
    is NUL-terminated and the permission bits use four big-endian bytes.
    Links contribute their target text, never the bytes at that target.
    """
    digest = hashlib.sha256()
    mode = path.lstat().st_mode
    if stat.S_ISREG(mode):
        with path.open("rb") as stream:
            for chunk in iter(lambda: stream.read(1024 * 1024), b""):
                digest.update(chunk)
        return digest.hexdigest()
    if not stat.S_ISDIR(mode):
        raise ValueError(f"expected a regular file or directory: {path}")
    for item in sorted(_entries(path), key=lambda entry: entry.relative_to(path).as_posix()):
        name = os.fsencode(item.relative_to(path).as_posix())
        mode = item.lstat().st_mode
        if stat.S_ISLNK(mode):
            kind, data = b"symlink", os.fsencode(os.readlink(item))
        elif stat.S_ISDIR(mode):
            kind, data = b"directory", b""
        elif stat.S_ISREG(mode):
            kind, data = b"file", item.read_bytes()
        else:
            raise ValueError(f"unsupported bundle entry: {item}")
        digest.update(len(name).to_bytes(8, "big"))
        digest.update(name)
        digest.update(kind + b"\0" + stat.S_IMODE(mode).to_bytes(4, "big"))
        digest.update(len(data).to_bytes(8, "big"))
        digest.update(data)
    return digest.hexdigest()
