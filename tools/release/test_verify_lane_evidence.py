import hashlib
import json
import shutil
import struct
import tempfile
import unittest
from unittest import mock
from pathlib import Path

import verify_lane_evidence as tool


def sha(data):
    return hashlib.sha256(data).hexdigest()


def wav_of(pcm):
    return (b"RIFF" + struct.pack("<I", 36 + len(pcm)) + b"WAVEfmt " + struct.pack("<IHHIIHH", 16, 3, 2, 48000, 384000, 8, 32)
            + b"data" + struct.pack("<I", len(pcm)) + pcm)


def build(directory, heard=2, callbacks=4):
    directory.mkdir(parents=True, exist_ok=True)
    window = "w-1-48000-1-4"
    rows = "".join(json.dumps({"index": j, "heard_lane_index": heard}) + "\n" for j in range(callbacks))
    (directory / "callback-entry.jsonl").write_text(rows)
    manifest = {"schema": tool.SCHEMA, "window_id": window, "heard_lane_index": heard, "launch_heard_lane_index": heard, "observed_heard_lane_mask": 1 << heard,
                "heard_lane_fixed": True,
                "callback_count": callbacks, "block_size": 1, "sample_rate": 48000,
                "first_outer_index": 0, "last_outer_index": callbacks - 1, "callback_entry_file": "callback-entry.jsonl",
                "callback_entry_sha256": sha(rows.encode()), "lanes": []}
    for lane in range(4):
        entry = {"index": lane, "processor_id": lane + 1, "window_id": window,
                 "first_outer_index": 0, "last_outer_index": callbacks - 1}
        for direction in ("input", "output"):
            pcm = struct.pack("<8f", *[lane + 0.1 * n + (0.5 if direction == "output" else 0) for n in range(8)])
            (directory / f"lane-{lane}-{direction}.f32le").write_bytes(pcm)
            (directory / f"lane-{lane}-{direction}.wav").write_bytes(wav_of(pcm))
            entry.update({f"{direction}_wav_file": f"lane-{lane}-{direction}.wav", f"{direction}_wav_sha256": sha(wav_of(pcm)),
                          f"{direction}_f32le_file": f"lane-{lane}-{direction}.f32le", f"{direction}_f32le_sha256": sha(pcm),
                          f"{direction}_f32le_frames": 4, f"{direction}_f32le_channels": 2})
        text = "".join(json.dumps({"lane": lane, "outer_index": j}) + "\n" for j in range(callbacks))
        (directory / f"lane-{lane}-callbacks.jsonl").write_text(text)
        entry.update({"callbacks_file": f"lane-{lane}-callbacks.jsonl", "callbacks_sha256": sha(text.encode())})
        manifest["lanes"].append(entry)
    point(manifest, heard)
    write(directory, manifest)


def point(manifest, heard):
    lane = manifest["lanes"][heard]
    manifest["heard_output_f32le_file"] = lane["output_f32le_file"]
    manifest["heard_output_f32le_sha256"] = lane["output_f32le_sha256"]


def write(directory, manifest):
    (directory / "lane-evidence.json").write_text(json.dumps(manifest))


class LaneEvidence(unittest.TestCase):
    def setUp(self):
        self.dir = Path(tempfile.mkdtemp(dir=Path(__file__).parent))
        self.addCleanup(lambda: shutil.rmtree(self.dir, ignore_errors=True))
        build(self.dir)
        self.manifest = json.loads((self.dir / "lane-evidence.json").read_text())

    def test_a_consistent_nonzero_heard_lane_passes_and_pins_that_lane(self):
        manifest = tool.check_manifest(self.dir, expected_heard_lane=2)
        self.assertEqual(manifest["heard_output_f32le_sha256"], manifest["lanes"][2]["output_f32le_sha256"])
        self.assertNotEqual(manifest["heard_output_f32le_sha256"], manifest["lanes"][0]["output_f32le_sha256"])

    def test_callback_entry_must_be_canonical_and_inside_the_directory(self):
        for name in ("../callback-entry.jsonl", str(self.dir / "callback-entry.jsonl")):
            write(self.dir, dict(self.manifest, callback_entry_file=name))
            with self.subTest(name=name), self.assertRaises(tool.EvidenceError):
                tool.check_manifest(self.dir)
        outside = self.dir.parent / (self.dir.name + "-outside")
        outside.write_bytes((self.dir / "callback-entry.jsonl").read_bytes())
        self.addCleanup(outside.unlink)
        (self.dir / "callback-entry.jsonl").unlink()
        (self.dir / "callback-entry.jsonl").symlink_to(outside)
        write(self.dir, self.manifest)
        with self.assertRaises(tool.EvidenceError):
            tool.check_manifest(self.dir)

    def test_repinned_short_recordings_are_rejected_for_each_lane_and_direction(self):
        for index in range(4):
            for direction in ("input", "output"):
                build(self.dir)
                data = json.loads((self.dir / "lane-evidence.json").read_text())
                lane = data["lanes"][index]
                pcm = (self.dir / lane[f"{direction}_f32le_file"]).read_bytes()[:-8]
                wav = wav_of(pcm)
                (self.dir / lane[f"{direction}_f32le_file"]).write_bytes(pcm)
                (self.dir / lane[f"{direction}_wav_file"]).write_bytes(wav)
                lane[f"{direction}_f32le_sha256"] = sha(pcm)
                lane[f"{direction}_wav_sha256"] = sha(wav)
                lane[f"{direction}_f32le_frames"] = 3
                if index == data["heard_lane_index"] and direction == "output":
                    point(data, index)
                write(self.dir, data)
                with self.subTest(lane=index, direction=direction), self.assertRaisesRegex(tool.EvidenceError, "window frame count"):
                    tool.check_manifest(self.dir)

    def test_pointing_at_another_lane_is_refused_even_after_repinning_the_manifest(self):
        data = dict(self.manifest, heard_lane_index=0, launch_heard_lane_index=0, observed_heard_lane_mask=1)
        write(self.dir, data)  # heard_lane changed, the pin left on lane 2
        with self.assertRaisesRegex(tool.EvidenceError, "rendered output"):
            tool.check_manifest(self.dir)
        point(data, 0)  # repinned to lane 0's output: the entry rows still say lane 2
        write(self.dir, data)
        with self.assertRaisesRegex(tool.EvidenceError, "another heard lane"):
            tool.check_manifest(self.dir)
        data = dict(self.manifest)
        point(data, 0)  # only the mix digest moved
        write(self.dir, data)
        with self.assertRaises(tool.EvidenceError):
            tool.check_manifest(self.dir)

    def test_a_fully_repinned_manifest_and_entry_file_is_caught_by_the_requested_lane(self):
        build(self.dir, heard=0)  # wholly consistent, about lane 0
        tool.check_manifest(self.dir)
        with self.assertRaisesRegex(tool.EvidenceError, "requested 2"):
            tool.check_manifest(self.dir, expected_heard_lane=2)

    def test_launch_selection_and_observed_lane_must_agree_with_the_heard_lane(self):
        for change in ({"launch_heard_lane_index": 0}, {"observed_heard_lane_mask": 1}, {"observed_heard_lane_mask": 6},
                       {"heard_lane_fixed": False}):
            write(self.dir, dict(self.manifest, **change))
            with self.subTest(change=change), self.assertRaises(tool.EvidenceError):
                tool.check_manifest(self.dir)

    def test_every_integer_field_refuses_bools_and_floats(self):
        for field, bad in (("observed_heard_lane_mask", True), ("observed_heard_lane_mask", 4.0), ("callback_count", 4.0),
                           ("callback_count", True), ("sample_rate", 48000.0), ("heard_lane_index", True)):
            write(self.dir, dict(self.manifest, **{field: bad}))
            with self.subTest(field=field, value=repr(bad)), self.assertRaises(tool.EvidenceError):
                tool.check_manifest(self.dir)
        data = json.loads(json.dumps(self.manifest))
        data["lanes"][1]["output_f32le_frames"] = 4.0
        write(self.dir, data)
        with self.assertRaises(tool.EvidenceError):
            tool.check_manifest(self.dir)
        write(self.dir, self.manifest)
        for bad in (False, 2.0):
            rows = [json.loads(line) for line in (self.dir / "callback-entry.jsonl").read_text().splitlines()]
            rows[-1]["heard_lane_index"] = bad
            text = "".join(json.dumps(row) + "\n" for row in rows)
            (self.dir / "callback-entry.jsonl").write_text(text)
            write(self.dir, dict(self.manifest, callback_entry_sha256=sha(text.encode())))
            with self.subTest(row=repr(bad)), self.assertRaises(tool.EvidenceError):
                tool.check_manifest(self.dir)
        with self.assertRaises(tool.EvidenceError):
            build(self.dir)
            tool.check_manifest(self.dir, expected_heard_lane=True)

    def test_a_zero_or_malformed_wav_header_is_refused_even_after_repinning(self):
        path = self.dir / "lane-0-output.wav"
        good = path.read_bytes()
        for name, body in (("all zero", bytes(44) + good[44:]), ("wrong rate", good[:24] + struct.pack("<I", 44100) + good[28:]),
                           ("mono", good[:22] + struct.pack("<H", 1) + good[24:]), ("short", good[:40])):
            path.write_bytes(body)
            data = json.loads(json.dumps(self.manifest))
            data["lanes"][0]["output_wav_sha256"] = sha(body)
            write(self.dir, data)
            with self.subTest(name=name), self.assertRaises(tool.EvidenceError):
                tool.check_manifest(self.dir)

    def test_each_file_is_read_exactly_once_so_a_swapped_second_read_cannot_help(self):
        entry = self.dir / "callback-entry.jsonl"
        good = entry.read_bytes()
        rows = [json.loads(line) for line in good.splitlines()]
        rows[-1]["heard_lane_index"] = 3
        bad = "".join(json.dumps(row) + "\n" for row in rows).encode()
        entry.write_bytes(bad)
        write(self.dir, dict(self.manifest, callback_entry_sha256=sha(bad)))
        real = Path.read_bytes
        reads = []

        def swapped(path):
            data = real(path)
            if path == entry:
                reads.append(1)
                entry.write_bytes(good)  # what a second read would see
            return data

        with mock.patch.object(Path, "read_bytes", swapped):
            with self.assertRaises(tool.EvidenceError):
                tool.check_manifest(self.dir, 2)
        self.assertEqual(len(reads), 1)

    def test_swapped_output_files_cannot_make_another_lane_the_heard_one(self):
        data = json.loads(json.dumps(self.manifest))
        a, b = data["lanes"][0], data["lanes"][2]
        for key in ("output_wav_file", "output_wav_sha256", "output_f32le_file", "output_f32le_sha256"):
            a[key], b[key] = b[key], a[key]
        point(data, 0)  # lane 0's references now name lane 2's output, and the pin follows them
        data.update(heard_lane_index=0, launch_heard_lane_index=0, observed_heard_lane_mask=1)
        write(self.dir, data)
        with self.assertRaisesRegex(tool.EvidenceError, "must be lane-0-output"):
            tool.check_manifest(self.dir, 0)
        data = json.loads(json.dumps(self.manifest))
        data["heard_output_f32le_file"] = "lane-0-output.f32le"  # the pin names another lane's file
        write(self.dir, data)
        with self.assertRaises(tool.EvidenceError):
            tool.check_manifest(self.dir)
        data = json.loads(json.dumps(self.manifest))
        data["lanes"][1]["callbacks_file"] = "lane-2-callbacks.jsonl"
        write(self.dir, data)
        with self.assertRaises(tool.EvidenceError):
            tool.check_manifest(self.dir)

    def test_repeated_gapped_or_reordered_outer_indices_are_refused_in_every_file(self):
        def repin_entry(rows):
            text = "".join(json.dumps(row) + "\n" for row in rows)
            (self.dir / "callback-entry.jsonl").write_text(text)
            write(self.dir, dict(self.manifest, callback_entry_sha256=sha(text.encode())))

        good = [{"index": j, "heard_lane_index": 2} for j in range(4)]
        for name, rows in (("all zero", [{"index": 0, "heard_lane_index": 2}] * 4),
                           ("gap", [dict(good[0]), dict(good[1]), dict(good[3]), dict(good[3])]),
                           ("reordered", [good[1], good[0], good[2], good[3]]),
                           ("extra", good + [{"index": 4, "heard_lane_index": 2}]), ("short", good[:3])):
            repin_entry(rows)
            with self.subTest(file="entry", case=name), self.assertRaises(tool.EvidenceError):
                tool.check_manifest(self.dir)
        repin_entry(good)
        tool.check_manifest(self.dir)
        for name, order in (("repeat", [0, 0, 0, 0]), ("reordered", [1, 0, 2, 3]), ("gap", [0, 1, 3, 3])):
            data = json.loads(json.dumps(self.manifest))
            text = "".join(json.dumps({"lane": 1, "outer_index": j}) + "\n" for j in order)
            (self.dir / "lane-1-callbacks.jsonl").write_text(text)
            data["lanes"][1]["callbacks_sha256"] = sha(text.encode())
            write(self.dir, data)
            with self.subTest(file="lane callbacks", case=name), self.assertRaises(tool.EvidenceError):
                tool.check_manifest(self.dir)
        text = "".join(json.dumps({"lane": 3, "outer_index": j}) + "\n" for j in range(4))
        (self.dir / "lane-1-callbacks.jsonl").write_text(text)  # rows that name another lane
        data = json.loads(json.dumps(self.manifest))
        data["lanes"][1]["callbacks_sha256"] = sha(text.encode())
        write(self.dir, data)
        with self.assertRaises(tool.EvidenceError):
            tool.check_manifest(self.dir)
        write(self.dir, dict(self.manifest, last_outer_index=9))
        with self.assertRaises(tool.EvidenceError):
            tool.check_manifest(self.dir)

    def test_shifted_indices_and_contradicting_lane_bounds_are_refused(self):
        # A whole capture renumbered 1..4 in every file and both bounds is still not zero-based.
        rows = [{"index": j + 1, "heard_lane_index": 2} for j in range(4)]
        text = "".join(json.dumps(row) + "\n" for row in rows)
        (self.dir / "callback-entry.jsonl").write_text(text)
        data = json.loads(json.dumps(self.manifest))
        data.update(first_outer_index=1, last_outer_index=4, callback_entry_sha256=sha(text.encode()))
        for lane in data["lanes"]:
            lane.update(first_outer_index=1, last_outer_index=4)
            body = "".join(json.dumps({"lane": lane["index"], "outer_index": j + 1}) + "\n" for j in range(4))
            (self.dir / lane["callbacks_file"]).write_text(body)
            lane["callbacks_sha256"] = sha(body.encode())
        write(self.dir, data)
        with self.assertRaisesRegex(tool.EvidenceError, "zero-based"):
            tool.check_manifest(self.dir)
        # The shifted files above must not leak into the cases below: start from a clean capture each time.
        for key, value in (("first_outer_index", 1), ("last_outer_index", 2), ("window_id", "w-other")):
            build(self.dir)
            data = json.loads((self.dir / "lane-evidence.json").read_text())
            tool.check_manifest(self.dir)  # clean and passing before the one change
            data["lanes"][2][key] = value
            write(self.dir, data)
            with self.subTest(key=key), self.assertRaises(tool.EvidenceError):
                tool.check_manifest(self.dir)
        build(self.dir)
        data = json.loads((self.dir / "lane-evidence.json").read_text())
        del data["lanes"][3]["last_outer_index"]
        write(self.dir, data)
        with self.assertRaises(tool.EvidenceError):
            tool.check_manifest(self.dir)

    def test_missing_null_or_empty_window_ids_are_refused_even_when_shared(self):
        for bad in (None, "", 7, ["w"]):
            build(self.dir)
            data = json.loads((self.dir / "lane-evidence.json").read_text())
            data["window_id"] = bad
            for lane in data["lanes"]:
                lane["window_id"] = bad  # every lane agrees with the top level
            write(self.dir, data)
            with self.subTest(top_level=repr(bad)), self.assertRaisesRegex(tool.EvidenceError, "window_id"):
                tool.check_manifest(self.dir)
        build(self.dir)
        data = json.loads((self.dir / "lane-evidence.json").read_text())
        del data["window_id"]
        for lane in data["lanes"]:
            del lane["window_id"]
        write(self.dir, data)
        with self.assertRaisesRegex(tool.EvidenceError, "window_id"):
            tool.check_manifest(self.dir)

    def test_tampered_payload_wav_or_digest_is_refused(self):
        (self.dir / "lane-1-output.f32le").write_bytes(b"\0" * 32)
        with self.assertRaises(tool.EvidenceError):
            tool.check_manifest(self.dir)
        build(self.dir)
        pcm = (self.dir / "lane-3-input.f32le").read_bytes()
        (self.dir / "lane-3-input.wav").write_bytes(wav_of(pcm[::-1]))
        with self.assertRaises(tool.EvidenceError):
            tool.check_manifest(self.dir)

    def test_bad_heard_lane_values_and_reused_processor_ids_are_refused(self):
        for value in (4, -1, True, 2.0, "2"):
            data = dict(self.manifest, heard_lane_index=value)
            write(self.dir, data)
            with self.subTest(value=repr(value)):
                with self.assertRaises(tool.EvidenceError):
                    tool.check_manifest(self.dir)
        data = json.loads(json.dumps(self.manifest))
        data["lanes"][3]["processor_id"] = data["lanes"][2]["processor_id"]
        write(self.dir, data)
        with self.assertRaises(tool.EvidenceError):
            tool.check_manifest(self.dir)


if __name__ == "__main__":
    unittest.main()
