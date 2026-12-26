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
