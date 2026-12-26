"""Deterministic SHA-256 for a regular file or a macOS bundle tree."""

import hashlib
import os
import stat
from contextlib import contextmanager
from pathlib import Path


def _path_parts(path: Path):
    """Return absolute components without following caller-controlled links."""
    absolute = os.path.abspath(os.fspath(path))
    for system_link in ("/var", "/tmp"):
        if absolute == system_link or absolute.startswith(system_link + os.sep):
            # macOS exposes these stable system aliases. Resolve only this
            # prefix so TemporaryDirectory paths remain usable, while every
            # bundle-controlled ancestor is opened with O_NOFOLLOW below.
            absolute = os.path.realpath(system_link) + absolute[len(system_link):]
            break
    parts = Path(absolute).parts
    if len(parts) < 2:
        raise ValueError(f"expected a path below the filesystem root: {path}")
    return parts


@contextmanager
def _open_regular_file(path: Path, expected=None):
    """Pin every parent directory while opening and checking a regular file."""
    parts = _path_parts(path)
    if expected is None:
        expected = path.lstat()
    if not stat.S_ISREG(expected.st_mode):
        raise ValueError("expected a regular file")
    directory_flags = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW
    parent_fd = os.open(parts[0], directory_flags)
    fd = None
    try:
        for component in parts[1:-1]:
            next_fd = os.open(component, directory_flags, dir_fd=parent_fd)
            os.close(parent_fd)
            parent_fd = next_fd
        fd = os.open(parts[-1], os.O_RDONLY | os.O_NONBLOCK | os.O_NOFOLLOW,
                     dir_fd=parent_fd)
        opened = os.fstat(fd)
        if not stat.S_ISREG(opened.st_mode) or not os.path.samestat(opened, expected):
            raise ValueError(f"file replaced before reading: {path}")
        yield fd, parent_fd, parts[-1], expected
        current = os.stat(parts[-1], dir_fd=parent_fd, follow_symlinks=False)
        if not _same_entry(current, expected):
            raise ValueError(f"file changed during fingerprinting: {path}")
    finally:
        if fd is not None:
            os.close(fd)
        os.close(parent_fd)


def read_regular_file(path: Path, expected=None) -> bytes:
    """Reject a link, FIFO or replacement between enumeration and reading."""
    with _open_regular_file(path, expected) as (fd, _parent_fd, _name, _identity):
        with os.fdopen(fd, "rb", closefd=False) as stream:
            data = stream.read()
        if os.fstat(fd).st_size != len(data):
            raise ValueError(f"file changed during fingerprinting: {path}")
        return data


def _hash_regular_file(path: Path, expected) -> str:
    digest = hashlib.sha256()
    with _open_regular_file(path, expected) as (fd, _parent_fd, _name, _identity):
        with os.fdopen(fd, "rb", closefd=False) as stream:
            size = 0
            for chunk in iter(lambda: stream.read(1024 * 1024), b""):
                digest.update(chunk)
                size += len(chunk)
        if os.fstat(fd).st_size != size:
            raise ValueError(f"file changed during fingerprinting: {path}")
    return digest.hexdigest()


def _same_entry(current, expected) -> bool:
    return (os.path.samestat(current, expected)
            and current.st_mode == expected.st_mode
            and current.st_size == expected.st_size
            and current.st_mtime_ns == expected.st_mtime_ns
            and current.st_ctime_ns == expected.st_ctime_ns)


@contextmanager
def _open_directory(path: Path, expected=None):
    """Open a directory and pin every parent while it is being traversed."""
    parts = _path_parts(path)
    if expected is None:
        expected = path.lstat()
    if not stat.S_ISDIR(expected.st_mode) or stat.S_ISLNK(expected.st_mode):
        raise ValueError("expected a real directory")
    directory_flags = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW
    parent_fd = os.open(parts[0], directory_flags)
    fd = None
    try:
        for component in parts[1:-1]:
            next_fd = os.open(component, directory_flags, dir_fd=parent_fd)
            os.close(parent_fd)
            parent_fd = next_fd
        fd = os.open(parts[-1], directory_flags, dir_fd=parent_fd)
        opened = os.fstat(fd)
        if not _same_entry(opened, expected):
            raise ValueError(f"directory replaced before reading: {path}")
        yield fd, parent_fd, parts[-1], expected
        current = os.stat(parts[-1], dir_fd=parent_fd, follow_symlinks=False)
        if not _same_entry(current, expected):
            raise ValueError(f"directory changed during fingerprinting: {path}")
    finally:
        if fd is not None:
            os.close(fd)
        os.close(parent_fd)


@contextmanager
def _open_regular_file_at(directory_fd, name, expected, path):
    """Open a regular child through its already-pinned parent directory."""
    fd = None
    try:
        fd = os.open(name, os.O_RDONLY | os.O_NONBLOCK | os.O_NOFOLLOW,
                     dir_fd=directory_fd)
        opened = os.fstat(fd)
        if not stat.S_ISREG(opened.st_mode) or not _same_entry(opened, expected):
            raise ValueError(f"file replaced before reading: {path}")
        yield fd
        current = os.stat(name, dir_fd=directory_fd, follow_symlinks=False)
        if not _same_entry(current, expected):
            raise ValueError(f"file changed during fingerprinting: {path}")
    finally:
        if fd is not None:
            os.close(fd)


def _bundle_records(directory_fd, relative_dir, root, expected):
    """Collect bundle entries using only descriptor-relative operations."""
    records = []
    for name in os.listdir(directory_fd):
        entry = os.stat(name, dir_fd=directory_fd, follow_symlinks=False)
        relative = relative_dir / name
        display = root / relative
        mode = entry.st_mode
        if stat.S_ISDIR(mode):
            directory_flags = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW
            child_fd = os.open(name, directory_flags, dir_fd=directory_fd)
            try:
                opened = os.fstat(child_fd)
                if not _same_entry(opened, entry):
                    raise ValueError(f"directory replaced before reading: {display}")
                records.extend(_bundle_records(child_fd, relative, root, entry))
                current = os.stat(name, dir_fd=directory_fd, follow_symlinks=False)
                if not _same_entry(current, entry):
                    raise ValueError(f"directory changed during fingerprinting: {display}")
            finally:
                os.close(child_fd)
            records.append((relative, b"directory", mode, b""))
        elif stat.S_ISLNK(mode):
            data = os.fsencode(os.readlink(name, dir_fd=directory_fd))
            current = os.stat(name, dir_fd=directory_fd, follow_symlinks=False)
            if not _same_entry(current, entry):
                raise ValueError(f"link changed during fingerprinting: {display}")
            records.append((relative, b"symlink", mode, data))
        elif stat.S_ISREG(mode):
            with _open_regular_file_at(directory_fd, name, entry, display) as fd:
                with os.fdopen(fd, "rb", closefd=False) as stream:
                    data = stream.read()
                if os.fstat(fd).st_size != len(data):
                    raise ValueError(f"file changed during fingerprinting: {display}")
            records.append((relative, b"file", mode, data))
        else:
            raise ValueError(f"unsupported bundle entry: {display}")
    current = os.fstat(directory_fd)
    if not _same_entry(current, expected):
        raise ValueError(f"directory changed during fingerprinting: {root / relative_dir}")
    return records


def sha256(path: Path, *, observe=None) -> str:
    """Hash file bytes, or sorted relative names, kinds, modes and payloads.

    Names and payloads use unsigned 64-bit big-endian byte counts. The kind
    is NUL-terminated and the permission bits use four big-endian bytes.
    Links contribute their target text, never the bytes at that target.
    For a bundle, observe(relative_path, kind, data) receives each relative
    Path and the exact kind and payload bytes hashed. An exception aborts
    hashing. Use observed entries only after the digest succeeds.
    """
    digest = hashlib.sha256()
    root_entry = path.lstat()
    mode = root_entry.st_mode
    if stat.S_ISREG(mode):
        return _hash_regular_file(path, root_entry)
    if not stat.S_ISDIR(mode):
        raise ValueError(f"expected a regular file or directory: {path}")
    with _open_directory(path, root_entry) as (root_fd, _parent_fd, _name, _identity):
        records = _bundle_records(root_fd, Path(), path, root_entry)
        for relative, kind, mode, data in sorted(records, key=lambda record: record[0].as_posix()):
            name = os.fsencode(relative.as_posix())
            digest.update(len(name).to_bytes(8, "big"))
            digest.update(name)
            digest.update(kind + b"\0" + stat.S_IMODE(mode).to_bytes(4, "big"))
            digest.update(len(data).to_bytes(8, "big"))
            digest.update(data)
            if observe is not None:
                observe(relative, kind, data)
    return digest.hexdigest()
