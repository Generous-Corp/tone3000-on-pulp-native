"""Operator staging with the same synthetic quad used by receipt replay."""
from contextlib import contextmanager, redirect_stdout
import errno
import io
import json
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys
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
        self.source.mkdir(mode=0o700)
        for pattern in ("lane-*.wav", "lane-*.f32le", "lane-*-callbacks.jsonl", "callback-entry.jsonl"):
            for path in self.root.glob(pattern):
                shutil.copyfile(path, self.source / path.name)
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
                self.assertFalse(os.path.lexists(self.dest))

    def test_independent_pins(self):
        data = (self.source / staging.RAW_NAMES[2]).read_bytes()
        (self.source / staging.RAW_NAMES[3]).write_bytes(data)
        self.refused(self.args[:-1] + [fixture.sha(data)])
        self.assertFalse(os.path.lexists(self.dest))

    def test_report_is_never_replay_evidence(self):
        with redirect_stdout(io.StringIO()):
            staging.main(self.args)
        report = self.dest / "staging.json"
        data = report.read_bytes()
        record = json.loads(data)
        self.assertEqual(record["scope"], "copy_only")
        self.assertEqual(record["notice"], "Staging does not qualify a capture. The staged set must pass "
                         "receipt replay. Intake never accepts this report as evidence.")
        self.case.item.update(a2_replay=str(report), a2_replay_sha256=fixture.sha(data))
        self.case.receipt["a2_replay_sha256"] = fixture.sha(data)
        with self.assertRaisesRegex(ValueError, "incorrect A2 replay fields or schema"):
            self.case.check()

    def test_only_receipt_replay_judges_callback_validity(self):
        self.case.raws[2]["callbacks"][17]["local_callback_index"] = 16
        data = fixture.raw_bytes(self.case.raws[2])
        (self.source / staging.RAW_NAMES[2]).write_bytes(data)
        self.args[9] = fixture.sha(data)
        with redirect_stdout(io.StringIO()):
            staging.main(self.args)
        for i, pin in enumerate(self.args[7:]):
            copy = self.dest / f"lane-{i}/raw.json"
            self.case.manifest["raw_lanes"][i] = {"path": str(copy), "sha256": pin}
        self.case.repin_manifest()
        with self.assertRaisesRegex(ValueError, "raw callback shape/discontinuity invalid"):
            self.case.check()

    def test_strict_json_for_manifest_and_each_copy(self):
        for slot, name in [(5, "lane-evidence.json"), *enumerate(staging.RAW_NAMES, 7)]:
            path = self.source / name
            original = path.read_bytes()
            for bad in (b'"x":NaN,', b'"x":1,"x":2,', b'"x":"\xed\xa0\x80",'):
                with self.subTest(name=name, bad=bad):
                    data = original.replace(b"{", b"{" + bad, 1)
                    path.write_bytes(data)
                    args = self.args.copy()
                    args[slot] = fixture.sha(data)
                    self.refused(args)
                    self.assertFalse(os.path.lexists(self.dest))
            path.write_bytes(original)

    def test_changed_copy_refused_without_report(self):
        original = staging.write_new
        for victim in range(4):
            def corrupt(parent, name, data, created):
                if fixture.sha(data) == self.pins[victim]:
                    data = data + b" "  # Still valid JSON. Only the independent copy digest changes.
                return original(parent, name, data, created)
            args = self.args.copy()
            output = self.root / f"corrupt-{victim}"
            args[3] = str(output)
            with self.subTest(lane=victim), mock.patch.object(staging, "write_new", corrupt):
                self.refused(args)
                self.assertFalse(output.exists())
                self.assertFalse((output / "staging.json").exists())

    def test_stored_name_for_each_original(self):
        for path in (self.manifest, *self.source.glob("lane-*-raw-a2.json")):
            alias = path.with_name(path.name.upper())
            path.rename(alias)
            try:
                with self.subTest(file=path.name):
                    self.refused(self.args)
                    self.assertFalse(os.path.lexists(self.dest))
            finally:
                alias.rename(path)

    def manifest_refused(self, **changes):
        self.manifest.write_bytes(fixture.raw_bytes(self.case.quad | changes))
        args = self.args.copy()
        args[5] = fixture.sha(self.manifest.read_bytes())
        args[3] = str(self.root / ("bad-" + args[5]))
        self.refused(args)
        self.assertFalse(Path(args[3]).exists())

    def test_stored_copy_name_before_read(self):
        path = self.root / "RAW.JSON"
        path.write_bytes(b"{}")
        alias = self.root / "raw.json"
        if not alias.exists():
            self.skipTest("case-sensitive filesystem")
        with staging.open_directory(self.root) as fd:
            expected = staging.entry(fd, alias.name)
            with mock.patch.object(staging.checker, "read_exact_bounded", side_effect=AssertionError("read")), \
                    self.assertRaises(ValueError):
                staging.read_at(fd, alias.name, expected, staging.private.RAW_LIMIT)

    def test_source_and_report_opened_names(self):
        real = staging.check_exact_name
        for victim in ("lane-evidence.json", *staging.RAW_NAMES, "staging.json"):
            seen = []
            def mismatch(fd, name):
                if name == victim:
                    seen.append(name)
                    raise ValueError("stored name mismatch")
                real(fd, name)
            with self.subTest(victim=victim), mock.patch.object(staging, "check_exact_name", mismatch):
                self.refused(self.args)
                self.assertEqual(seen, [victim])
                self.assertFalse(os.path.lexists(self.dest))

    def test_post_read_descriptor_and_path_independently(self):
        name = staging.RAW_NAMES[0]
        real = os.fstat
        with staging.open_directory(self.source) as parent:
            expected = staging.entry(parent, name)
            wrong = (expected[0], expected[1] + 1, *expected[2:])
            for target in ("descriptor", "path"):
                def read(fd, *args, **kwargs):
                    # Isolate one observation without changing the other.
                    if target == "descriptor":
                        fstat.return_value = self.manifest.stat()
                    else:
                        entry.return_value = wrong
                    return b"{}"
                with self.subTest(target=target), mock.patch.object(os, "fstat", wraps=real) as fstat, \
                        mock.patch.object(staging, "entry", wraps=staging.entry) as entry, \
                        mock.patch.object(staging.checker, "read_exact_bounded", read):
                    with self.assertRaisesRegex(ValueError, "evidence changed during read"):
                        staging.read_at(parent, name, expected, staging.private.RAW_LIMIT)

    def test_retained_source_detects_in_place_change(self):
        check = staging.Export.check
        def change(export):
            path = self.source / staging.RAW_NAMES[1]
            path.write_bytes(path.read_bytes() + b" ")
            self.assertEqual(staging.identity(os.fstat(export.fd)), export.root)
            check(export)
        with mock.patch.object(staging.Export, "check", change):
            self.refused(self.args)
        self.assertFalse(os.path.lexists(self.dest))

    def test_read_binds_both_file_and_entry(self):
        read = staging.checker.read_exact_bounded
        with staging.open_directory(self.source) as fd:
            for i, change in enumerate(("modify", "replace")):
                name = staging.RAW_NAMES[i]
                saved = staging.entry(fd, name)
                def alter(*args, **kwargs):
                    data = read(*args, **kwargs)
                    path = self.source / name
                    if change == "modify":
                        path.write_bytes(data + b" ")
                    else:
                        path.rename(self.root / "saved")
                        path.write_bytes(data)
                    return data
                with self.subTest(change=change), mock.patch.object(staging.checker, "read_exact_bounded", alter):
                    with self.assertRaisesRegex(ValueError, "evidence changed during read"):
                        staging.read_at(fd, name, saved, staging.private.RAW_LIMIT)

    def test_manifest_count_and_order(self):
        lanes = self.case.quad["lanes"]
        for bad in (None, {}, lanes[:-1], lanes + [lanes[0]], lanes[::-1], [lanes[1]] + lanes[1:],
                    [None] + lanes[1:], [{}] + lanes[1:], [lanes[0] | {"index": 1}] + lanes[1:],
                    [lanes[0] | {"index": False}] + lanes[1:], [lanes[0] | {"index": 0.0}] + lanes[1:]):
            with self.subTest(value=type(bad).__name__):
                self.manifest_refused(lanes=bad)

    def test_manifest_only_needs_names_and_lane_order(self):
        fields = {"callback_entry_file", "heard_output_f32le_file"}
        manifest = {key: self.case.quad[key] for key in fields}
        manifest["lanes"] = [{k: v for k, v in lane.items() if k == "index" or k.endswith("_file")}
                             for lane in self.case.quad["lanes"]]
        data = fixture.raw_bytes(manifest)
        self.manifest.write_bytes(data)
        self.args[5] = fixture.sha(data)
        with redirect_stdout(io.StringIO()):
            staging.main(self.args)
        self.assertEqual(json.loads((self.dest / "staging.json").read_bytes())["scope"], "copy_only")

    def test_repinned_manifest_names(self):
        for key in ("callback_entry_file", "heard_output_f32le_file"):
            with self.subTest(key=key):
                self.manifest_refused(**{key: "renamed"})
        lanes = self.case.quad["lanes"]
        for i, lane in enumerate(lanes):
            for key in ("callbacks_file", "input_wav_file", "output_wav_file", "input_f32le_file", "output_f32le_file"):
                with self.subTest(index=i, key=key):
                    self.manifest_refused(lanes=lanes[:i] + [lane | {key: "renamed"}] + lanes[i+1:])

    def test_exact_ancillary_inventory(self):
        other = self.source / "other"
        for path in sorted(self.source.iterdir()):
            if path == self.manifest or path.name in staging.RAW_NAMES:
                continue
            held = path.rename(self.root / "held")
            try:
                with self.subTest(name=path.name):
                    self.refused(self.args)
                    other.touch()
                    self.refused(self.args)
                    other.unlink()
            finally:
                held.rename(path)
        other.touch()
        self.refused(self.args)
        self.assertFalse(os.path.lexists(self.dest))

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
                self.assertFalse(os.path.lexists(self.dest))
        src.unlink()
        self.refused(self.args)
        self.assertFalse(os.path.lexists(self.dest))

    def test_oversize_before_read(self):
        for name, size, slot in (("lane-evidence.json", 65536, 5), (staging.RAW_NAMES[3], 2 << 20, 10)):
            path = self.source / name
            original = path.read_bytes()
            data = original.ljust(size + 1, b" ")
            path.write_bytes(data)
            args = self.args.copy()
            args[slot] = fixture.sha(data)
            with self.subTest(name=name), mock.patch.object(staging.checker, "read_exact_bounded",
                                                           wraps=staging.checker.read_exact_bounded) as read:
                self.refused(args)
                self.assertTrue(all(c.args[1] <= staging.private.RAW_LIMIT for c in read.call_args_list))
                self.assertFalse(os.path.lexists(self.dest))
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
        self.assertEqual(len(reads), 10)

    def test_existing_empty_directory(self):
        self.dest.mkdir(mode=0o700)
        self.refused(self.args)
        self.assertEqual(list(self.dest.iterdir()), [])

    def test_directory_collision_and_late_destination(self):
        hidden = self.root / ".stage-canary"
        hidden.mkdir()
        with mock.patch.object(staging.secrets, "token_hex", return_value="canary"):
            self.refused(self.args)
        self.assertTrue(hidden.is_dir())
        hidden.rmdir()
        publish = staging.publish
        def compete(parent, temp, name):
            self.dest.mkdir(mode=0o700)
            publish(parent, temp, name)
        with mock.patch.object(staging, "publish", compete):
            self.refused(self.args)
        self.assertEqual(list(self.dest.iterdir()), [])
        self.assertFalse(list(self.root.glob(".stage-*")))

    def test_root_modes_and_ownership(self):
        for path, mode in ((self.source, 0o720), (self.source, 0o702), (self.root, 0o750),
                           (self.root, 0o701), (self.root, 0o1700)):
            with self.subTest(path=path.name, mode=mode):
                path.chmod(mode)
                try:
                    with mock.patch.object(staging, "Export", side_effect=AssertionError("opened before mode check")):
                        self.refused(self.args)
                finally:
                    path.chmod(0o700)
        real = os.fstat
        for path in (self.source, self.root):
            def different_uid(fd):
                info = real(fd)
                if os.path.samestat(info, path.stat()):
                    values = list(info)
                    values[stat.ST_UID] = os.geteuid() + 1
                    return os.stat_result(values)
                return info
            with self.subTest(path=path.name), mock.patch.object(os, "fstat", different_uid), \
                    mock.patch.object(staging, "Export", side_effect=AssertionError("opened before owner check")):
                self.refused(self.args)
        self.assertFalse(os.path.lexists(self.dest))

    def test_destination_mode_changed_before_publish(self):
        sync = os.fsync
        def relax(fd):
            sync(fd)
            self.root.chmod(0o755)
        try:
            with mock.patch.object(os, "fsync", relax):
                self.refused(self.args)
        finally:
            self.root.chmod(0o700)
        self.assertFalse(os.path.lexists(self.dest))

    def replace_transaction(self, hidden):
        original = self.root / hidden
        original.rename(self.root / "retained")
        original.mkdir(mode=0o700)
        (original / "keep").write_bytes(b"sentinel")
        return original

    def test_substitution_before_transaction_open(self):
        original = os.open
        def exchange(name, flags, *args, **kwargs):
            if str(name).startswith(".stage-"):
                self.replace_transaction(name)
            return original(name, flags, *args, **kwargs)
        with mock.patch.object(os, "open", exchange):
            self.refused(self.args)
        self.assertFalse(os.path.lexists(self.dest))
        hidden, = self.root.glob(".stage-*")
        self.assertTrue((hidden / "keep").is_file())
        self.assertEqual((hidden / "keep").read_bytes(), b"sentinel")

    def test_substitution_at_cleanup_rmdir(self):
        original = os.rmdir
        def exchange(name, *args, **kwargs):
            if str(name).startswith(".stage-"):
                self.replace_transaction(name)
            return original(name, *args, **kwargs)
        with mock.patch.object(os, "rmdir", exchange), mock.patch.object(os, "fsync", side_effect=OSError(errno.EIO, "sync")):
            self.refused(self.args)
        hidden, = self.root.glob(".stage-*")
        self.assertTrue((hidden / "keep").is_file())
        self.assertEqual((hidden / "keep").read_bytes(), b"sentinel")
        self.assertEqual(list((self.root / "retained").iterdir()), [])
        self.assertFalse(os.path.lexists(self.dest))

    def test_substitution_during_descriptor_cleanup(self):
        original = os.unlink
        def exchange(name, *args, **kwargs):
            hidden, = self.root.glob(".stage-*")
            self.replace_transaction(hidden.name)
            lane = hidden / "lane-0"
            lane.mkdir(mode=0o700)
            (lane / "raw.json").write_bytes(b"unrelated")
            return original(name, *args, **kwargs)
        with mock.patch.object(os, "unlink", exchange), mock.patch.object(os, "fsync", side_effect=OSError(errno.EIO, "sync")):
            self.refused(self.args)
        hidden, = self.root.glob(".stage-*")
        self.assertEqual((hidden / "lane-0/raw.json").read_bytes(), b"unrelated")
        self.assertEqual(list((self.root / "retained").iterdir()), [])

    def test_substitution_at_exclusive_rename(self):
        publish = staging.publish
        def exchange(parent, hidden, name):
            self.replace_transaction(hidden)
            publish(parent, hidden, name)
        with mock.patch.object(staging, "publish", exchange):
            self.refused(self.args)
        self.assertEqual((self.dest / "keep").read_bytes(), b"sentinel")
        self.assertTrue((self.root / "retained/staging.json").is_file())

    def test_first_directory_open_failure_cli(self):
        # Fail the actual directory open after mkdir, before a descriptor
        # exists to identify the directory for safe cleanup.
        script = """
import errno
import os
import sys
import stage_a2_raw_lanes

def fail_open(event, args):
    if event == "open" and str(args[0]).startswith(".stage-") and args[2] & os.O_DIRECTORY:
        raise OSError(errno.EIO, "private open failure", args[0])

sys.addaudithook(fail_open)
stage_a2_raw_lanes.main()
"""
        result = subprocess.run([sys.executable, "-E", "-B", "-c", script, *self.args],
                                cwd=Path(staging.__file__).parent, capture_output=True)
        self.assertEqual(result.returncode, 1)
        self.assertEqual(result.stdout, b"")
        self.assertEqual(result.stderr, b"refused: invalid or unavailable quad staging evidence\n")
        self.assertFalse(os.path.lexists(self.dest))
        hidden, = self.root.glob(".stage-*")
        self.assertEqual(list(hidden.iterdir()), [])
        hidden.rmdir()

    def test_first_transaction_stat_error(self):
        real_stat = os.stat
        for substitute in (False, True):
            injected = False
            def fail_first(path, *args, **kwargs):
                nonlocal injected
                if not injected and str(path).startswith(".stage-") and kwargs.get("dir_fd") is not None:
                    injected = True
                    if substitute:
                        hidden = self.root / path
                        hidden.rename(self.root / "moved")
                        hidden.mkdir(mode=0o700)
                        (hidden / "keep").touch()
                    raise OSError(errno.EIO, "injected stat failure")
                return real_stat(path, *args, **kwargs)
            with self.subTest(substitute=substitute), mock.patch.object(os, "stat", fail_first), \
                    mock.patch.object(staging, "write_new", side_effect=AssertionError("write before identity check")):
                self.refused(self.args)
                self.assertTrue(injected)
                self.assertFalse(os.path.lexists(self.dest))
                hidden = list(self.root.glob(".stage-*"))
                self.assertEqual(len(hidden), int(substitute))
                if substitute:
                    self.assertTrue((hidden[0] / "keep").is_file())

    def test_source_root_path_binding(self):
        # Move only an ancestor. The retained export directory and every
        # entry still have their original identities and timestamps.
        parent = self.root / "container"
        parent.mkdir(mode=0o700)
        source = self.source.rename(parent / "export")
        self.args[1] = str(source)
        check = staging.Export.check
        def swap_ancestor(export):
            moved = parent.rename(self.root / "moved")
            source.mkdir(parents=True)
            self.assertEqual(staging.identity((moved / "export").stat()), export.root)
            check(export)
        with mock.patch.object(staging.Export, "check", swap_ancestor):
            with self.assertRaisesRegex(ValueError, "staging root changed"):
                staging.stage(source, self.dest, self.args[5], self.pins)
        self.assertFalse(os.path.lexists(self.dest))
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
        self.assertFalse(os.path.lexists(self.dest))
        self.assertFalse(list(self.root.glob(".stage-*")))

    def test_sync_before_publication(self):
        order = []
        publish, sync = staging.publish, os.fsync
        def record_sync(fd):
            order.append("dir" if stat.S_ISDIR(os.fstat(fd).st_mode) else "file")
            sync(fd)
        def record_publish(parent, temp, name):
            self.assertFalse(os.path.lexists(self.dest))
            order.append("rename")
            publish(parent, temp, name)
            self.assertTrue((self.dest / "staging.json").is_file())
        with mock.patch.object(os, "fsync", record_sync), mock.patch.object(staging, "publish", record_publish), \
                redirect_stdout(io.StringIO()):
            staging.main(self.args)
        self.assertEqual(order, ["file", "dir"] * 5 + ["rename", "dir"])

    def test_sync_failure_boundaries(self):
        sync = os.fsync
        for boundary in range(1, 12):
            count = 0
            def fail(fd):
                nonlocal count
                count += 1
                if count == boundary:
                    raise OSError(errno.EIO, "injected sync failure")
                sync(fd)
            with self.subTest(boundary=boundary), mock.patch.object(os, "fsync", fail):
                self.refused(self.args)
                self.assertEqual(os.path.lexists(self.dest), boundary == 11)
                self.assertFalse(list(self.root.glob(".stage-*")))
        self.assertTrue((self.dest / "staging.json").is_file())
        for index, pin in enumerate(self.pins):
            self.assertEqual(fixture.sha((self.dest / f"lane-{index}/raw.json").read_bytes()), pin)

    def test_replacement_before_rename(self):
        sync = os.fsync
        for mode in ("rewrite", "replace", "lane", "report", "source", "root", "transaction"):
            count = 0
            destination = self.root / ("new-" + mode)
            args = self.args.copy()
            args[3] = str(destination)
            def swap(fd):
                nonlocal count
                sync(fd)
                count += 1
                if count != 10:
                    return
                output, = self.root.glob(".stage-*")
                lane = output / "lane-0"
                copy = lane / "raw.json"
                if mode == "rewrite":
                    copy.write_bytes(b"bad")
                elif mode in ("replace", "report", "source"):
                    victim = {"replace": copy, "report": output / "staging.json", "source": self.manifest}[mode]
                    original = self.root / ("old-" + mode)
                    victim.rename(original)
                    victim.write_bytes(original.read_bytes())
                elif mode == "lane":
                    lane.rename(output / "old")
                    lane.mkdir()
                elif mode == "root":
                    self.source.rename(self.root / "original")
                    self.source.mkdir(mode=0o700)
                else:
                    output.rename(self.root / "our-stage")
                    output.mkdir()
                    (output / "keep").touch()
            with self.subTest(mode=mode), mock.patch.object(os, "fsync", swap):
                try:
                    self.refused(args)
                    self.assertFalse(os.path.lexists(destination))
                finally:
                    if mode == "root":
                        self.source.rmdir()
                        (self.root / "original").rename(self.source)
                if mode == "transaction":
                    self.assertTrue(next(self.root.glob(".stage-*/keep")).is_file())
                elif mode in ("replace", "report", "lane"):
                    # Unowned replacement entries are left in quarantine.
                    remaining, = self.root.glob(".stage-*")
                    remaining.rename(self.root / ("quarantine-" + mode))
                else:
                    self.assertFalse(list(self.root.glob(".stage-*")))

    def test_destination_parent_replaced(self):
        parent = self.root / "parent"
        parent.mkdir(mode=0o700)
        self.args[3] = str(parent / "new")
        write = staging.write_new
        def move(fd, name, data, created):
            if name == "staging.json":
                parent.rename(self.root / "moved")
                parent.mkdir(mode=0o700)
            return write(fd, name, data, created)
        with mock.patch.object(staging, "write_new", move):
            self.refused(self.args)
        self.assertEqual(list((self.root / "moved").iterdir()), [])
        self.assertEqual(list(parent.iterdir()), [])

    def test_report_readback(self):
        write = staging.write_new
        def corrupt(fd, name, data, created):
            return write(fd, name, b"{}" if name == "staging.json" else data, created)
        with mock.patch.object(staging, "write_new", corrupt):
            self.refused(self.args)
        self.assertFalse(os.path.lexists(self.dest))

    def test_exclusive_temporary(self):
        for name in ("raw.json", "staging.json"):
            path = self.root / name
            path.write_bytes(b"prior")
            with staging.open_directory(self.root) as parent, self.assertRaises(FileExistsError):
                staging.write_new(parent, name, b"candidate", [])
            self.assertEqual(path.read_bytes(), b"prior")

    def test_source_inventory_checked_after_read(self):
        sync = os.fsync
        def change(fd):
            sync(fd)
            if not (self.source / "raw.failed.json").exists():
                (self.source / "raw.failed.json").touch()
        with mock.patch.object(os, "fsync", change):
            self.refused(self.args)
        self.assertFalse(os.path.lexists(self.dest))

    def test_descriptor_source_swap(self):
        # The retained directory has wrong bytes. A substituted pathname has
        # the expected bytes for one read, and is restored before final checks.
        sibling = self.root / "substitute"
        sibling.mkdir()
        name = staging.RAW_NAMES[0]
        original = self.source / name
        (sibling / name).write_bytes(original.read_bytes())
        original.write_bytes(b"{}")
        held = self.root / "held"
        read = staging.read_at
        calls = []
        def exchange(parent, child, expected, limit):
            if child != name:
                return read(parent, child, expected, limit)
            self.source.rename(held)
            sibling.rename(self.source)
            try:
                calls.append(os.path.samestat(os.fstat(parent), held.stat()))
                data = read(parent, child, expected, limit)
                self.assertEqual(data, b"{}")
                return data
            finally:
                self.source.rename(sibling)
                held.rename(self.source)
        with mock.patch.object(staging, "read_at", exchange):
            self.refused(self.args)
        self.assertEqual(calls, [True])
        self.assertFalse(os.path.lexists(self.dest))

    def test_single_link_at_read_and_inventory(self):
        target = self.source / staging.RAW_NAMES[2]
        os.link(target, self.root / "linked")
        with staging.open_directory(self.source) as fd:
            with self.assertRaisesRegex(ValueError, "expected a regular export file"):
                staging.Export(fd)
            saved = staging.entry(fd, target.name)
            with self.assertRaisesRegex(ValueError, "evidence file replaced"):
                staging.read_at(fd, target.name, saved, staging.private.RAW_LIMIT)

    def test_ancillary_must_be_a_file(self):
        target = self.source / "lane-1-input.wav"
        target.unlink()
        target.mkdir()
        self.refused(self.args)
        self.assertFalse(os.path.lexists(self.dest))

    def test_cleanup_skips_replaced_copy(self):
        def replace(fd):
            output, = self.root.glob(".stage-*")
            path = output / "lane-0/raw.json"
            path.rename(self.root / "moved-copy")
            path.write_bytes(b"replacement")
            raise OSError(errno.EIO, "sync")
        with mock.patch.object(os, "fsync", replace):
            self.refused(self.args)
        self.assertFalse(os.path.lexists(self.dest))
        hidden = list(self.root.glob(".stage-*"))
        self.assertEqual(len(hidden), 1)
        self.assertTrue((hidden[0] / "lane-0/raw.json").is_file())
        self.assertEqual((hidden[0] / "lane-0/raw.json").read_bytes(), b"replacement")

    def test_cleanup_skips_empty_substitute(self):
        original = os.unlink
        def substitute(name, *args, **kwargs):
            hidden, = self.root.glob(".stage-*")
            hidden.rename(self.root / "moved")
            hidden.mkdir(mode=0o700)
            return original(name, *args, **kwargs)
        with mock.patch.object(os, "unlink", substitute), mock.patch.object(os, "fsync", side_effect=OSError(errno.EIO, "sync")):
            self.refused(self.args)
        self.assertEqual(len(list(self.root.glob(".stage-*"))), 1)
        self.assertEqual(list((self.root / "moved").iterdir()), [])

    def test_inode_mismatch_before_read(self):
        with staging.open_directory(self.source) as fd:
            saved = staging.entry(fd, staging.RAW_NAMES[0])
            other = (saved[0], saved[1] + 1, *saved[2:])
            with mock.patch.object(staging.checker, "read_exact_bounded", side_effect=AssertionError("read")), \
                    self.assertRaises(ValueError):
                staging.read_at(fd, staging.RAW_NAMES[0], other, staging.private.RAW_LIMIT)

    def test_inventory_limit_and_single_scan(self):
        self.assertEqual(len(list(self.source.iterdir())), 26)
        self.assertEqual(staging.MAX_ENTRIES, 26)
        before = os.scandir
        scans = []
        def count(fd):
            self.assertIsInstance(fd, int)
            if os.path.samestat(os.fstat(fd), self.source.stat()):
                scans.append(fd)
            return before(fd)
        with mock.patch.object(os, "scandir", count), redirect_stdout(io.StringIO()):
            staging.main(self.args)
        self.assertEqual(len(scans), 1)

    def test_enumeration_stops_at_first_excess_entry(self):
        @contextmanager
        def bounded(fd):
            def items():
                with scandir(fd) as real:
                    yield from real
                yield extra
                self.fail("consumed beyond the first excess entry")
            yield items()
        scandir = os.scandir
        extra = mock.Mock()
        extra.stat.side_effect = AssertionError("stat beyond the limit")
        with staging.open_directory(self.source) as fd, mock.patch.object(os, "scandir", bounded):
            with self.assertRaisesRegex(ValueError, "too many export entries"):
                staging.Export(fd)

    def test_canonical_nested_destination(self):
        nested = self.source / "nested"
        nested.mkdir(mode=0o700)
        # Refuse containment before inventory validation can mask it.
        with mock.patch.object(staging, "Export", side_effect=AssertionError("reached inventory")):
            with self.assertRaisesRegex(ValueError, "use a separate destination"):
                staging.stage(self.source, nested / "new", self.args[5], self.pins)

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
            with mock.patch.object(os, "mkdir", side_effect=AssertionError("created before containment check")):
                self.refused(args)
            self.assertFalse(os.path.lexists(self.dest))
        path = self.source / "lane-3-raw-a2.json"
        original = self.root / "original"
        path.rename(original)
        path.symlink_to(original)
        self.refused(self.args)
        path.unlink()
        os.link(original, path)
        self.refused(self.args)
        self.assertFalse(os.path.lexists(self.dest))


if __name__ == "__main__":
    unittest.main()
