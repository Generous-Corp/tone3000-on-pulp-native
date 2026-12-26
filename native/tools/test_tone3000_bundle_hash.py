#!/usr/bin/env python3
"""Focused tests for the descriptor-safe bundle hash helper."""

import hashlib
import importlib.util
import os
import tempfile
import unittest
from pathlib import Path
from unittest import mock


MODULE_PATH = Path(__file__).with_name("tone3000_bundle_hash.py")
SPEC = importlib.util.spec_from_file_location("tone3000_bundle_hash", MODULE_PATH)
assert SPEC and SPEC.loader
MODULE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MODULE)


class Tone3000BundleHashTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.bundle = self.root / "TONE3000.vst3"
        contents = self.bundle / "Contents"
        contents.mkdir(parents=True)
        (contents / "binary").write_bytes(b"exact plugin bytes")
        contents.chmod(0o755)
        (contents / "binary").chmod(0o755)

    def tearDown(self):
        self.temp.cleanup()

    def test_selected_directory_key_rejects_changed_directory_or_file(self):
        entry = self.bundle.stat()
        key = (entry.st_dev, entry.st_ino)
        self.assertEqual(MODULE.sha256(self.bundle, bundle_key=key), MODULE.sha256(self.bundle))
        self.bundle.rename(self.root / "old")
        self.bundle.mkdir()
        with self.assertRaisesRegex(ValueError, "selected bundle directory"):
            MODULE.sha256(self.bundle, bundle_key=key)
        plain = self.root / "file"
        plain.write_bytes(b"not a bundle")
        current = plain.stat()
        with self.assertRaisesRegex(ValueError, "selected bundle directory"):
            MODULE.sha256(plain, bundle_key=(current.st_dev, current.st_ino))

    def test_regular_file_api_and_digest_shape_remain_stable(self):
        path = self.root / "fixture.bin"
        data = b"fixture bytes\x00"
        path.write_bytes(data)

        self.assertEqual(MODULE.read_regular_file(path), data)
        self.assertEqual(MODULE.sha256(path), hashlib.sha256(data).hexdigest())
        self.assertEqual(
            MODULE.sha256(self.bundle),
            "ddf3e924c1ff92aed168a3a79af399b9df04daea256c8d085b3595dfce4d4c8e",
        )

    def test_symlink_hashes_pace_target_text_without_following_target(self):
        target = self.root / "PACE.framework"
        (target / "Contents").mkdir(parents=True)
        (target / "Contents" / "binary").write_bytes(b"outside bytes")
        link = self.bundle / "Contents" / "PACE.framework"
        link.symlink_to("../../PACE.framework", target_is_directory=True)
        observed = []

        digest = MODULE.sha256(self.bundle, observe=lambda *entry: observed.append(entry))
        self.assertIn((Path("Contents/PACE.framework"), b"symlink", b"../../PACE.framework"),
                      observed)
        target.joinpath("Contents", "binary").write_bytes(b"changed outside bytes")
        self.assertEqual(digest, MODULE.sha256(self.bundle))

        link.unlink()
        link.symlink_to("./PACE.framework", target_is_directory=True)
        self.assertNotEqual(digest, MODULE.sha256(self.bundle))

    def test_arbitrary_symlink_ancestor_is_rejected(self):
        real_parent = self.root / "real-parent"
        real_parent.mkdir()
        self.bundle.rename(real_parent / self.bundle.name)
        alias_parent = self.root / "alias-parent"
        alias_parent.symlink_to(real_parent, target_is_directory=True)

        with self.assertRaises(OSError):
            MODULE.sha256(alias_parent / self.bundle.name)

    def test_parent_components_cannot_hide_a_symlink_or_missing_directory(self):
        other = self.root / "other"
        subdir = other / "subdir"
        subdir.mkdir(parents=True)
        second = other / self.bundle.name
        (second / "Contents").mkdir(parents=True)
        (second / "Contents/binary").write_bytes(b"other bytes")
        link = self.root / "alias"
        link.symlink_to(subdir, target_is_directory=True)
        for ancestor in (link, self.root / "missing"):
            path = ancestor / ".." / self.bundle.name
            with self.subTest(ancestor=ancestor), self.assertRaises((OSError, ValueError)):
                MODULE.sha256(path)
            with self.subTest(ancestor=ancestor), self.assertRaises((OSError, ValueError)):
                MODULE.read_regular_file(path / "Contents/binary")
        direct = subdir / ".." / self.bundle.name
        self.assertEqual(MODULE.sha256(direct), MODULE.sha256(second))
        self.assertEqual(MODULE.read_regular_file(direct / "Contents/binary"), b"other bytes")

    def test_regular_file_symlink_and_nonregular_entries_are_rejected(self):
        file_alias = self.root / "binary-alias"
        file_alias.symlink_to(self.bundle / "Contents" / "binary")
        with self.assertRaises(ValueError):
            MODULE.sha256(file_alias)

        fifo = self.bundle / "Contents" / "fifo"
        os.mkfifo(fifo)
        with self.assertRaisesRegex(ValueError, "unsupported bundle entry"):
            MODULE.sha256(self.bundle)

        root_fifo = self.root / "root-fifo"
        os.mkfifo(root_fifo)
        with self.assertRaises(ValueError):
            MODULE.sha256(root_fifo)

    def test_replaced_reader_is_rejected_without_leaking_descriptors(self):
        binary = self.bundle / "Contents" / "binary"
        real_open = MODULE.os.open
        real_close = MODULE.os.close
        open_fds = set()
        replaced = False

        def open_and_replace(name, flags, *args, **kwargs):
            nonlocal replaced
            if name == "binary" and not replaced and kwargs.get("dir_fd") is not None:
                binary.unlink()
                binary.write_bytes(b"replacement bytes")
                replaced = True
            fd = real_open(name, flags, *args, **kwargs)
            open_fds.add(fd)
            return fd

        def close_and_track(fd):
            open_fds.discard(fd)
            return real_close(fd)

        with mock.patch.object(MODULE.os, "open", side_effect=open_and_replace), \
                mock.patch.object(MODULE.os, "close", side_effect=close_and_track), \
                self.assertRaisesRegex(ValueError, "replaced before reading"):
            MODULE.sha256(self.bundle)
        self.assertTrue(replaced)
        self.assertFalse(open_fds)

    def test_metadata_change_after_read_is_rejected(self):
        binary = self.bundle / "Contents" / "binary"
        real_stat = MODULE.os.stat
        binary_stats = 0

        def stat_and_change(name, *args, **kwargs):
            nonlocal binary_stats
            if name == "binary" and kwargs.get("follow_symlinks") is False:
                binary_stats += 1
                if binary_stats == 2:
                    binary.chmod(0o644)
            return real_stat(name, *args, **kwargs)

        with mock.patch.object(MODULE.os, "stat", side_effect=stat_and_change), \
                self.assertRaisesRegex(ValueError, "changed during fingerprinting"):
            MODULE.sha256(self.bundle)

    def test_late_nested_write_is_rejected_before_observation(self):
        binary = self.bundle / "Contents" / "binary"
        collect = MODULE._bundle_records
        observed = []

        def collect_then_write(fd, relative, root, expected):
            records = collect(fd, relative, root, expected)
            if relative == Path():
                binary.write_bytes(b"other plugin bytes")
                os.utime(binary, (100, 100))
            return records

        with mock.patch.object(MODULE, "_bundle_records", collect_then_write):
            with self.assertRaisesRegex(ValueError, "changed during fingerprinting"):
                MODULE.sha256(self.bundle)
            binary.write_bytes(b"exact plugin bytes")
            with self.assertRaisesRegex(ValueError, "changed during fingerprinting"):
                MODULE.sha256(self.bundle, observe=lambda *entry: observed.append(entry))
        self.assertEqual(observed, [])

    def test_observer_cannot_change_an_already_observed_file(self):
        binary = self.bundle / "Contents" / "binary"
        (self.bundle / "last").touch()

        def observe(relative, kind, data):
            if relative == Path("last"):
                binary.chmod(0o644)

        with self.assertRaisesRegex(ValueError, "changed during fingerprinting"):
            MODULE.sha256(self.bundle, observe=observe)

    def test_observer_replacement_is_rejected_before_stale_callback(self):
        binary = self.bundle / "Contents" / "binary"
        replacement = self.root / "replacement"
        replacement.write_bytes(b"other plugin bytes")
        replacement.chmod(0o755)
        observed = []

        def observe(relative, kind, data):
            observed.append(relative)
            if relative == Path("Contents"):
                replacement.replace(binary)

        with self.assertRaisesRegex(ValueError, "changed during fingerprinting"):
            MODULE.sha256(self.bundle, observe=observe)
        self.assertEqual(observed, [Path("Contents")])

    def test_observer_cannot_rebind_the_bundle_parent(self):
        parent = self.root / "plugins"
        parent.mkdir()
        bundle = self.bundle.rename(parent / self.bundle.name)
        observed = []

        def observe(relative, kind, data):
            observed.append(relative)
            if relative == Path("Contents"):
                parent.rename(self.root / "moved")
                (bundle / "Contents").mkdir(parents=True)
                (bundle / "Contents" / "binary").write_bytes(b"new plugin")

        with self.assertRaisesRegex(ValueError, "changed during fingerprinting"):
            MODULE.sha256(bundle, observe=observe)
        self.assertEqual(observed, [Path("Contents")])

    def test_parent_close_failure_releases_successor_without_retry(self):
        real_open, real_close = os.open, os.close
        for path in (self.bundle, self.bundle / "Contents" / "binary"):
            with self.subTest(path=path):
                live = set()
                closed = []

                def track_open(*args, **kwargs):
                    fd = real_open(*args, **kwargs)
                    live.add(fd)
                    return fd

                def fail_first_close(fd):
                    closed.append(fd)
                    if fd in live:
                        live.remove(fd)
                        real_close(fd)
                    if len(closed) == 1:
                        raise OSError("injected close failure")

                try:
                    with mock.patch.object(os, "open", track_open), \
                            mock.patch.object(os, "close", fail_first_close), \
                            self.assertRaisesRegex(OSError, "injected close failure"):
                        MODULE.sha256(path)
                    self.assertFalse(live)
                    self.assertEqual(len(closed), len(set(closed)))
                finally:
                    for fd in live:
                        real_close(fd)

    def test_directory_replacement_cannot_be_followed_and_closes_descriptors(self):
        nested = self.bundle / "Contents" / "Nested"
        nested.mkdir()
        outside = self.root / "outside-Nested"
        (outside / "Child").mkdir(parents=True)
        real_open = MODULE.os.open
        real_close = MODULE.os.close
        open_fds = set()
        replaced = False

        def open_and_replace(name, flags, *args, **kwargs):
            nonlocal replaced
            if name == "Nested" and not replaced and kwargs.get("dir_fd") is not None:
                nested.rename(self.root / "original-Nested")
                nested.symlink_to(outside, target_is_directory=True)
                replaced = True
            fd = real_open(name, flags, *args, **kwargs)
            open_fds.add(fd)
            return fd

        def close_and_track(fd):
            open_fds.discard(fd)
            return real_close(fd)

        with mock.patch.object(MODULE.os, "open", side_effect=open_and_replace), \
                mock.patch.object(MODULE.os, "close", side_effect=close_and_track), \
                self.assertRaises(OSError):
            MODULE.sha256(self.bundle)
        self.assertTrue(replaced)
        self.assertFalse(open_fds)

    def test_observer_failure_closes_all_descriptors(self):
        real_open = MODULE.os.open
        real_close = MODULE.os.close
        open_fds = set()

        def open_and_track(*args, **kwargs):
            fd = real_open(*args, **kwargs)
            open_fds.add(fd)
            return fd

        def close_and_track(fd):
            open_fds.discard(fd)
            return real_close(fd)

        with mock.patch.object(MODULE.os, "open", side_effect=open_and_track), \
                mock.patch.object(MODULE.os, "close", side_effect=close_and_track), \
                self.assertRaisesRegex(RuntimeError, "stop"):
            MODULE.sha256(self.bundle, observe=lambda *_: (_ for _ in ()).throw(RuntimeError("stop")))
        self.assertFalse(open_fds)


if __name__ == "__main__":
    unittest.main()
