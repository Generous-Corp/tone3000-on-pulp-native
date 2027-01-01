"""Deterministic SHA-256 for a regular file or a macOS bundle tree."""

import hashlib
import os
import stat
import sys
from contextlib import contextmanager
from pathlib import Path


# Bundle hashing retains each payload for the observer. Bound each allocation
# before opening its stream. Streaming hashes of standalone files are unaffected.
MAX_FILE_BYTES = 512 * 1024 * 1024
MAX_BUNDLE_BYTES = 1 << 30


def _path_parts(path: Path):
    """Return absolute components without following caller-controlled links."""
    # abspath would erase a link or a missing parent in "alias/../bundle"
    # before the descriptor walk has a chance to reject it.
    parts = (Path.cwd() / path).parts if not path.is_absolute() else path.parts
    if len(parts) < 2 or parts[-1] == "..":
        raise ValueError(f"expected a path below the filesystem root: {path}")
    if sys.platform == "darwin" and parts[1] in ("var", "tmp"):
        # Expand only the two fixed macOS aliases without following any links.
        parts = ("/", "private", *parts[1:])
    return parts


@contextmanager
def _open_parent(parts, root_fd=None):
    """Walk one component at a time, borrowing root_fd for relative paths."""
    parent_fd = root_fd
    try:
        for component in parts[:-1]:
            previous = parent_fd
            parent_fd = os.open(component, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW,
                                dir_fd=previous)
            # Own the successor before close, which may fail after releasing the fd.
            if previous != root_fd:
                os.close(previous)
        yield parent_fd
    finally:
        if parent_fd != root_fd:
            os.close(parent_fd)


def _same_entry(current, expected) -> bool:
    return (os.path.samestat(current, expected)
            and current.st_mode == expected.st_mode
            and current.st_size == expected.st_size
            and current.st_mtime_ns == expected.st_mtime_ns
            and current.st_ctime_ns == expected.st_ctime_ns)


def _check_entry(parts, expected, root_fd=None):
    with _open_parent(parts, root_fd) as parent_fd:
        current = os.stat(parts[-1], dir_fd=parent_fd, follow_symlinks=False)
        if not _same_entry(current, expected):
            raise ValueError(f"entry changed during fingerprinting: {Path(*parts)}")


@contextmanager
def _open_entry_at(directory_fd, name, expected, path):
    """Pin a regular file or directory and verify its binding on exit."""
    if stat.S_ISDIR(expected.st_mode):
        flags = os.O_DIRECTORY
    elif stat.S_ISREG(expected.st_mode):
        flags = os.O_NONBLOCK
    else:
        raise ValueError(f"expected a regular file or directory: {path}")
    fd = os.open(name, os.O_RDONLY | os.O_NOFOLLOW | flags, dir_fd=directory_fd)
    try:
        if not _same_entry(os.fstat(fd), expected):
            raise ValueError(f"entry replaced before reading: {path}")
        yield fd
        current = os.stat(name, dir_fd=directory_fd, follow_symlinks=False)
        if not _same_entry(current, expected):
            raise ValueError(f"entry changed during fingerprinting: {path}")
    finally:
        os.close(fd)


def _read_regular_file_at(directory_fd, name, expected, path, *, check_opened=None):
    if not stat.S_ISREG(expected.st_mode):
        raise ValueError("expected a regular file")
    if not 0 <= expected.st_size <= MAX_FILE_BYTES:
        raise ValueError("bundle file is too large or changed while reading")
    with _open_entry_at(directory_fd, name, expected, path) as fd:
        if check_opened is not None:
            check_opened(fd, name)
        with os.fdopen(fd, "rb", closefd=False) as stream:
            data = stream.read(expected.st_size + 1)
        if len(data) != expected.st_size or os.fstat(fd).st_size != len(data):
            raise ValueError(f"file changed during fingerprinting: {path}")
        return data


def read_regular_file(path: Path, expected=None, *, check_opened=None) -> bytes:
    """Reject a link, FIFO or replacement between enumeration and reading."""
    parts = _path_parts(path)
    with _open_parent(parts) as parent_fd:
        if expected is None:
            expected = os.stat(parts[-1], dir_fd=parent_fd, follow_symlinks=False)
        data = _read_regular_file_at(parent_fd, parts[-1], expected, path, check_opened=check_opened)
    _check_entry(parts, expected)
    return data


def _hash_regular_file(fd, path: Path) -> str:
    digest = hashlib.sha256()
    with os.fdopen(fd, "rb", closefd=False) as stream:
        size = 0
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
            size += len(chunk)
    if os.fstat(fd).st_size != size:
        raise ValueError(f"file changed during fingerprinting: {path}")
    return digest.hexdigest()


def _charge_payload(remaining, size):
    if not 0 <= size <= remaining:
        raise ValueError("bundle payload exceeds size limit")
    return remaining - size


def _bundle_records(directory_fd, relative_dir, root, expected):
    """Share one payload budget across the entire traversal, including sibling directories."""
    records = []
    _collect_records(directory_fd, relative_dir, root, expected, records, MAX_BUNDLE_BYTES)
    return records


def _collect_records(directory_fd, relative_dir, root, expected, records, remaining):
    for name in os.listdir(directory_fd):
        entry = os.stat(name, dir_fd=directory_fd, follow_symlinks=False)
        relative = relative_dir / name
        display = root / relative
        mode = entry.st_mode
        if stat.S_ISDIR(mode):
            with _open_entry_at(directory_fd, name, entry, display) as child_fd:
                remaining = _collect_records(child_fd, relative, root, entry, records, remaining)
            records.append((relative, b"directory", entry, b""))
        elif stat.S_ISLNK(mode):
            data = os.fsencode(os.readlink(name, dir_fd=directory_fd))
            current = os.stat(name, dir_fd=directory_fd, follow_symlinks=False)
            if not _same_entry(current, entry):
                raise ValueError(f"link changed during fingerprinting: {display}")
            remaining = _charge_payload(remaining, len(data))
            records.append((relative, b"symlink", entry, data))
        elif stat.S_ISREG(mode):
            remaining = _charge_payload(remaining, entry.st_size)
            data = _read_regular_file_at(directory_fd, name, entry, display)
            records.append((relative, b"file", entry, data))
        else:
            raise ValueError(f"unsupported bundle entry: {display}")
    current = os.fstat(directory_fd)
    if not _same_entry(current, expected):
        raise ValueError(f"directory changed during fingerprinting: {root / relative_dir}")
    return remaining


def _hash_bundle(root_fd, path, root_entry, observe):
    records = _bundle_records(root_fd, Path(), path, root_entry)
    records.sort(key=lambda record: record[0].as_posix())
    digest = hashlib.sha256()
    for relative, kind, entry, data in records:
        name = os.fsencode(relative.as_posix())
        digest.update(len(name).to_bytes(8, "big"))
        digest.update(name)
        digest.update(kind + b"\0" + stat.S_IMODE(entry.st_mode).to_bytes(4, "big"))
        digest.update(len(data).to_bytes(8, "big"))
        digest.update(data)

    # Check the whole collection before exposing any bytes. A callback can
    # change a later entry before delivery, or an earlier one after delivery.
    if observe is not None:
        for relative, _, entry, _ in records:
            _check_entry(relative.parts, entry, root_fd)
        for relative, kind, entry, data in records:
            # A pinned directory can outlive its original path.
            _check_entry(path.parts, root_entry)
            _check_entry(relative.parts, entry, root_fd)
            observe(relative, kind, data)
    for relative, _, entry, _ in records:
        _check_entry(relative.parts, entry, root_fd)
    return digest.hexdigest()


def sha256(path: Path, *, observe=None, bundle_key=None) -> str:
    """Hash file bytes, or sorted relative names, kinds, modes and payloads.

    Names and payloads use unsigned 64-bit big-endian byte counts. The kind
    is NUL-terminated and the permission bits use four big-endian bytes.
    Links contribute their target text, never the bytes at that target.
    For a bundle, observe(relative_path, kind, data) receives each relative
    Path and the exact kind and payload bytes hashed. An exception aborts
    hashing. Use observed entries only after the digest succeeds.
    Supply bundle_key=(device, inode) to require that exact directory.
    """
    parts = _path_parts(path)
    with _open_parent(parts) as parent_fd:
        entry = os.stat(parts[-1], dir_fd=parent_fd, follow_symlinks=False)
        if bundle_key is not None and (not stat.S_ISDIR(entry.st_mode)
                                       or (entry.st_dev, entry.st_ino) != bundle_key):
            raise ValueError(f"expected the selected bundle directory: {path}")
        with _open_entry_at(parent_fd, parts[-1], entry, path) as fd:
            if stat.S_ISREG(entry.st_mode):
                result = _hash_regular_file(fd, path)
            else:
                result = _hash_bundle(fd, Path(*parts), entry, observe)
    _check_entry(parts, entry)
    return result
