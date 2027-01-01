"""Operator staging with the same synthetic quad used by receipt replay."""
from contextlib import redirect_stdout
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
                original(parent, name, data)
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
