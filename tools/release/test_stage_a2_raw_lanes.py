"""Operator staging with the same synthetic quad used by receipt replay."""
from contextlib import redirect_stdout
import errno
import io
import json
import os
from pathlib import Path
import stat
import unittest
from unittest import mock

import stage_a2_raw_lanes as staging
import test_live_a2_quad_replay as fixture


class Staging(unittest.TestCase):
    def setUp(self):
        self.case = fixture.QuadReplay()
        self.addCleanup(self.case.doCleanups)
        self.case.setUp()
        self.root = self.case.root
        self.source = self.root / "export"
        self.source.mkdir()
        self.dest = self.root / "new"
        self.manifest = self.source / "lane-evidence.json"
        self.manifest.write_bytes(fixture.raw_bytes(self.case.quad))
        self.pins = []
        for index, raw in enumerate(self.case.raws):
            path = self.source / f"lane-{index}-raw-a2.json"
            payload = fixture.raw_bytes(raw)
            path.write_bytes(payload)
            self.pins.append(fixture.sha(payload))
        self.args = ["--source", str(self.source), "--destination", str(self.dest),
                     "--manifest-sha256", fixture.sha(self.manifest.read_bytes()), "--raw-sha256", *self.pins]

    def refused(self, args):
        with redirect_stdout(io.StringIO()) as out, self.assertRaises(SystemExit) as failure:
            staging.main(args)
        self.assertEqual(str(failure.exception), "refused: invalid or unavailable quad staging evidence")
        self.assertEqual(out.getvalue(), "")

    def test_originals_and_report_match_staged_replay(self):
        with redirect_stdout(io.StringIO()) as out:
            staging.main(self.args)
        report = self.dest / "staging.json"
        before = report.read_bytes()
        self.assertEqual(out.getvalue(), f"staging.json SHA-256 {fixture.sha(before)}\n")
        self.assertEqual(stat.S_IMODE(report.stat().st_mode), 0o600)
        self.assertEqual(stat.S_IMODE(self.dest.stat().st_mode), 0o700)
        record = json.loads(before)
        self.assertEqual(record["manifest_sha256"], self.args[5])
        for index, (entry, pin) in enumerate(zip(record["lanes"], self.pins, strict=True)):
            self.assertEqual(entry, dict(index=index, source=f"lane-{index}-raw-a2.json",
                                         source_sha256=pin, copy=f"lane-{index}/raw.json", copy_sha256=pin))
            src = self.source / entry["source"]
            copy = self.dest / entry["copy"]
            self.assertEqual(stat.S_IMODE(copy.stat().st_mode), 0o600)
            self.assertEqual(stat.S_IMODE(copy.parent.stat().st_mode), 0o700)
            self.assertFalse(os.path.samefile(src, copy))
            self.assertEqual(src.read_bytes(), copy.read_bytes())
            self.assertEqual(fixture.sha(src.read_bytes()), pin)
            self.case.manifest["raw_lanes"][index] = {"path": str(copy), "sha256": pin}
        self.case.repin_manifest()
        self.assertEqual(self.case.check()["a2_raw_lane_sha256"], self.pins)
        self.refused(self.args)
        self.assertEqual(report.read_bytes(), before)

    def test_pin_mismatch_and_substitution_before_copy(self):
        for index in (5, 7, 8, 9, 10):
            args = self.args.copy()
            args[index] = "a" * 64
            with self.subTest(index=index):
                self.refused(args)
                self.assertFalse(self.dest.exists())
        args = self.args.copy()
        args[-1] = args[-2]
        self.refused(args)
        self.assertFalse(self.dest.exists())
        for field, value in (("instance_id", 101), ("process_id", False), ("target_count", 513),
                             ("callbacks", self.case.raws[3]["callbacks"][:-1])):
            path = self.source / "lane-3-raw-a2.json"
            path.write_bytes(fixture.raw_bytes(self.case.raws[3] | {field: value}))
            with self.subTest(field=field):
                self.refused(self.args[:-1] + [fixture.sha(path.read_bytes())])
                self.assertFalse(self.dest.exists())

    def test_incomplete_or_nonzero_route(self):
        for fields in ({"complete": False}, {"heard_lane_index": 1}, {"heard_lane_index": False}):
            self.manifest.write_bytes(fixture.raw_bytes(self.case.quad | fields))
            args = self.args.copy()
            args[5] = fixture.sha(self.manifest.read_bytes())
            self.refused(args)
            self.assertFalse(self.dest.exists())

    def test_changed_copy_refused_without_report(self):
        original = staging.write_new
        for victim in range(4):
            def corrupt(parent, name, data):
                if fixture.sha(data) == self.pins[victim]:
                    data = data[:-1] + b" "
                return original(parent, name, data)
            args = self.args.copy()
            output = self.root / f"corrupt-{victim}"
            args[3] = str(output)
            with self.subTest(lane=victim), mock.patch.object(staging, "write_new", corrupt):
                self.refused(args)
                self.assertTrue((output / f"lane-{victim}" / "raw.json").is_file())
                self.assertFalse((output / "staging.json").exists())

    def test_stored_name_for_each_original(self):
        for path in (self.manifest, *self.source.glob("lane-*-raw-a2.json")):
            alias = path.with_name(path.name.upper())
            path.rename(alias)
            try:
                with self.subTest(file=path.name):
                    self.refused(self.args)
                    self.assertFalse(self.dest.exists())
            finally:
                alias.rename(path)

    def manifest_refused(self, **changes):
        self.manifest.write_bytes(fixture.raw_bytes(self.case.quad | changes))
        args = self.args.copy()
        args[5] = fixture.sha(self.manifest.read_bytes())
        args[3] = str(self.root / ("bad-" + args[5]))
        self.refused(args)
        self.assertFalse(Path(args[3]).exists())

    def test_manifest_inventory_and_recording(self):
        lanes = self.case.quad["lanes"]
        for bad in (lanes[:-1], lanes + [lanes[0]], [lanes[0] | {"index": 1}] + lanes[1:],
                    [lanes[0] | {"window_id": "wrong"}] + lanes[1:],
                    [lanes[0] | {"window_target": 1}] + lanes[1:]):
            with self.subTest(size=len(bad)):
                self.manifest_refused(lanes=bad)
        for field, value in (("schema", "other"), ("recorder_valid", False), ("windows_aligned", False),
                             ("incomplete_reasons", ["gap"]), ("observed_heard_lane_mask", 2),
                             ("launch_heard_lane_index", 1), ("heard_lane_fixed", False),
                             ("window_id", "wrong"), ("frames", 1), ("first_outer_index", False), ("last_outer_index", 1),
                             ("callback_count", 1), ("sample_rate", 48000.0), ("block_size", 64.0)):
            with self.subTest(field=field):
                self.manifest_refused(**{field: value})

    def test_repinned_short_window(self):
        block = self.case.quad["block_size"]
        lanes = [lane | dict(window_callbacks=1, window_target=1, frames=block, last_outer_index=0)
                 for lane in self.case.quad["lanes"]]
        for index, raw in enumerate(self.case.raws):
            payload = fixture.raw_bytes(raw | dict(target_count=1, callback_count=1, callbacks=raw["callbacks"][:1]))
            (self.source / staging.RAW_NAMES[index]).write_bytes(payload)
            self.args[7 + index] = fixture.sha(payload)
        self.manifest_refused(callback_count=1, last_outer_index=0, frames=block, lanes=lanes)

    def test_raw_schema_and_lane(self):
        for field, value in (("schema", "diagnostic"), ("instance_id", 102), ("single_rig", False),
                             ("block_size", True), ("sample_rate", 44100), ("callback_count", 1)):
            payload = fixture.raw_bytes(self.case.raws[3] | {field: value})
            (self.source / staging.RAW_NAMES[3]).write_bytes(payload)
            with self.subTest(field=field):
                args = self.args[:-1] + [fixture.sha(payload)]
                args[3] = str(self.root / field)
                self.refused(args)
                self.assertFalse(Path(args[3]).exists())

    def test_source_inventory(self):
        src = self.source / staging.RAW_NAMES[3]
        for name in ("lane-4-raw-a2.json", "raw.failed.json", "raw.partial.json", "raw.json.partial",
                     "lane-3-raw-a2.json.partial", "RAW.FAILED.JSON"):
            extra = self.source / name
            with self.subTest(name=name):
                extra.write_bytes(src.read_bytes())
                self.refused(self.args)
                extra.unlink()
                src.rename(extra)
                try:
                    self.refused(self.args)
                finally:
                    extra.rename(src)
                self.assertFalse(self.dest.exists())
        src.unlink()
        self.refused(self.args)
        self.assertFalse(self.dest.exists())

    def test_oversize_before_read(self):
        for name, size, slot in (("lane-evidence.json", 65536, 5), (staging.RAW_NAMES[3], 2 << 20, 10)):
            path = self.source / name
            original = path.read_bytes()
            data = original.ljust(size + 1, b" ")
            path.write_bytes(data)
            args = self.args.copy()
            args[slot] = fixture.sha(data)
            with self.subTest(name=name), mock.patch.object(staging.private, "read_regular_file",
                                                           wraps=staging.private.read_regular_file) as read:
                self.refused(args)
                self.assertNotIn(path, [call.args[0] for call in read.call_args_list])
                self.assertFalse(self.dest.exists())
            path.write_bytes(original)

    def test_source_read_once_and_report_read_back(self):
        original_open, original_io = os.open, io.open
        reads = []
        def observe(path, flags, *args, **kwargs):
            if not flags & (os.O_WRONLY | os.O_DIRECTORY):
                reads.append(Path(path).name)
            return original_open(path, flags, *args, **kwargs)
        def observe_io(path, *args, **kwargs):
            if not isinstance(path, int):
                reads.append(Path(path).name)
            return original_io(path, *args, **kwargs)
        with mock.patch.object(os, "open", observe), mock.patch.object(io, "open", observe_io), \
                redirect_stdout(io.StringIO()):
            staging.main(self.args)
        for name in ("lane-evidence.json", *staging.RAW_NAMES, "staging.json"):
            self.assertEqual(reads.count(name), 1, name)
        self.assertEqual(reads.count("raw.json"), 4)

    def test_existing_directory_and_competing_files(self):
        self.dest.mkdir(mode=0o700)
        self.refused(self.args)
        self.assertEqual(list(self.dest.iterdir()), [])
        with staging.open_directory(self.dest) as parent:
            for name in ("raw.json", "staging.json"):
                path = self.dest / name
                path.write_bytes(b"prior")
                with self.assertRaises(FileExistsError):
                    staging.write_new(parent, name, b"candidate")
                self.assertEqual(path.read_bytes(), b"prior")
        self.assertFalse(list(self.dest.glob(".stage-*")))

    def test_exclusive_temporary_and_io_failure(self):
        temp = self.root / ".stage-canary"
        temp.write_bytes(b"preserve")
        with staging.open_directory(self.root) as parent:
            with mock.patch.object(staging.secrets, "token_hex", return_value="canary"):
                with self.assertRaises(FileExistsError):
                    staging.write_new(parent, "raw.json", b"data")
            self.assertEqual(temp.read_bytes(), b"preserve")
            temp.unlink()
            with mock.patch.object(os, "fsync", side_effect=OSError("sync failed")), self.assertRaises(OSError):
                staging.write_new(parent, "raw.json", b"data")
        self.assertFalse((self.root / "raw.json").exists())
        self.assertFalse(list(self.root.glob(".stage-*")))

    def test_disk_full_after_partial_write(self):
        original_fdopen = os.fdopen
        def partial(fd, mode, **kwargs):
            if mode == "wb":
                os.write(fd, b"x" * 13)
                raise OSError(errno.ENOSPC, "injected full disk")
            return original_fdopen(fd, mode, **kwargs)
        with mock.patch.object(os, "fdopen", partial):
            self.refused(self.args)
        self.assertEqual(list((self.dest / "lane-0").iterdir()), [])
        self.assertFalse((self.dest / "staging.json").exists())

    def test_sync_before_publication(self):
        order = []
        link, sync = os.link, os.fsync
        def record_sync(fd):
            order.append("dir" if stat.S_ISDIR(os.fstat(fd).st_mode) else "file")
            sync(fd)
        def record_link(*args, **kwargs):
            order.append("link")
            return link(*args, **kwargs)
        with staging.open_directory(self.root) as parent, mock.patch.object(os, "link", record_link), \
                mock.patch.object(os, "fsync", record_sync):
            staging.write_new(parent, "raw.json", b"data")
        self.assertEqual(order, ["file", "link", "dir"])

    def test_replacement_at_report_publication(self):
        original = staging.write_new
        for mode in ("rewrite", "replace", "directory", "report"):
            output = self.root / mode
            args = self.args.copy()
            args[3] = str(output)
            def swap(parent, name, data):
                if name == "staging.json":
                    lane = output / "lane-0"
                    copy = lane / "raw.json"
                    if mode == "rewrite":
                        copy.write_bytes(b"bad")
                    elif mode == "replace":
                        copy.rename(output / "old")
                        copy.write_bytes((output / "old").read_bytes())
                    elif mode == "directory":
                        lane.rename(output / "old")
                        lane.mkdir()
                    else:
                        data = b"{}"
                return original(parent, name, data)
            with self.subTest(mode=mode), mock.patch.object(staging, "write_new", swap):
                self.refused(args)
                self.assertFalse((output / "staging.json").exists())

    def test_case_alias_cannot_put_output_inside_original(self):
        alias = self.source.with_name(self.source.name.upper())
        if not alias.exists() or not self.source.samefile(alias):
            self.skipTest("case-sensitive filesystem")
        with staging.open_directory(self.source) as fd, staging.open_directory(self.source.parent) as root:
            other = os.open(alias.name, staging.DIRECTORY_FLAGS, dir_fd=root)
            try:
                with self.assertRaises(ValueError):
                    staging.require_separate(fd, other)
            finally:
                os.close(other)
        nested = self.source / "nested"
        nested.mkdir()
        for parent in (self.source, nested):
            with self.subTest(parent=parent.name):
                args = self.args.copy()
                args[1] = str(alias)
                output = parent / "new"
                args[3] = str(output)
                self.refused(args)
                self.assertFalse(output.exists())

    def test_physical_paths_only(self):
        link = self.root / "alias"
        link.symlink_to(self.root, target_is_directory=True)
        for index, value in ((1, link / "export"), (3, link / "new"), (3, self.source / "new"),
                             (3, self.source / ".." / "new"), (3, Path("relative"))):
            args = self.args.copy()
            args[index] = str(value)
            self.refused(args)
            self.assertFalse(self.dest.exists())
        path = self.source / "lane-3-raw-a2.json"
        original = self.root / "original"
        path.rename(original)
        path.symlink_to(original)
        self.refused(self.args)
        path.unlink()
        os.link(original, path)
        self.refused(self.args)
        self.assertFalse(self.dest.exists())


if __name__ == "__main__":
    unittest.main()
