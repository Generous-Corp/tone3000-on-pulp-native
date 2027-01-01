import hashlib
import json
import os
import shutil
import struct
import tempfile
import unittest
from array import array
from unittest import mock
from pathlib import Path

import verify_lane_evidence as tool


def sha(data):
    return hashlib.sha256(data).hexdigest()


def wav_of(pcm, rate=48000):
    return (b"RIFF" + struct.pack("<I", 36 + len(pcm)) + b"WAVEfmt " + struct.pack("<IHHIIHH", 16, 3, 2, rate, rate * 8, 8, 32)
            + b"data" + struct.pack("<I", len(pcm)) + pcm)


_PAYLOADS = {}


def payloads(frames):
    """Per lane (input, output) float32 payloads of a recorder-valid capture of frames frames: lane i plays
    fixture[n + offset_i] * gain_i of one lane 0 fixture, so the lanes are related exactly as the recorder relates them."""
    if frames not in _PAYLOADS:
        fixture = array("f", [((n * 37) % 2001 - 1000) / 1024.0 for n in range((frames + 3) * 2)])
        result = []
        for lane, (offset, gain) in enumerate(tool.PATHS):
            usable = array("f", [value * gain for value in fixture[offset * 2:(offset + frames) * 2]])
            output = array("f", [((n * 11 + lane * 101) % 977) / 2048.0 for n in range(frames * 2)])
            result.append((usable.tobytes(), output.tobytes()))
        _PAYLOADS[frames] = (fixture.tobytes(), result)
    return _PAYLOADS[frames]


def fixture_wav(frames):
    return wav_of(payloads(frames)[0])


def build(directory, heard=2, callbacks=None, block=128, rate=48000, process=1, processor_base=0):
    callbacks = tool.CALLBACK_CAPACITY[rate] if callbacks is None else callbacks
    directory.mkdir(parents=True, exist_ok=True)
    window = f"w-{process}-{rate}-1-{100 * (callbacks - 1) + 1}"
    rows = "".join(json.dumps({"index": j, "heard_lane_index": heard, "cycle_ns": 100 * j + 1, "observed_entry_steady_ns": 100 * j + 1, "outer_exit_steady_ns": 100 * j + 91, "frames": block}) + "\n" for j in range(callbacks))
    (directory / "callback-entry.jsonl").write_text(rows)
    fixture, lane_payloads = payloads(callbacks * block)
    manifest = {"schema": tool.SCHEMA, "window_id": window, "heard_lane_index": heard, "launch_heard_lane_index": heard, "observed_heard_lane_mask": 1 << heard,
                "heard_lane_fixed": True, "complete": True, "recorder_valid": True, "windows_aligned": True, "incomplete_reasons": [], "process_id": process, "first_cycle_ns": 1, "last_cycle_ns": 100 * (callbacks - 1) + 1,
                "callback_count": callbacks, "block_size": block, "sample_rate": rate, "frames": callbacks * block,
                "fixture_sha256": sha(wav_of(fixture)), "fixture_frames": callbacks * block + 3,
                "first_outer_index": 0, "last_outer_index": callbacks - 1, "callback_entry_file": "callback-entry.jsonl",
                "callback_entry_sha256": sha(rows.encode()), "lanes": []}
    quanta = callbacks * block * 48000 // (rate * 128)
    paced = lambda j: 1 + j * block * 48000 // (rate * 128)
    for lane in range(4):
        entry = {"index": lane, "process_id": process, "processor_id": processor_base + lane + 1, "window_id": window, "frames": callbacks * block, "channels": 2,
                 "single_rig": True, "window_callbacks": callbacks, "window_target": callbacks, "initial_gpu_blocks": 1, "final_gpu_blocks": quanta + 1,
                 "path_offset_frames": tool.PATHS[lane][0], "path_gain": tool.PATHS[lane][1], "added_latency_samples": tool.A2_ADDED_LATENCY[rate],
                 "first_outer_index": 0, "last_outer_index": callbacks - 1}
        for direction, pcm in zip(("input", "output"), lane_payloads[lane]):
            (directory / f"lane-{lane}-{direction}.f32le").write_bytes(pcm)
            (directory / f"lane-{lane}-{direction}.wav").write_bytes(wav_of(pcm, rate))
            entry.update({f"{direction}_wav_file": f"lane-{lane}-{direction}.wav", f"{direction}_wav_sha256": sha(wav_of(pcm, rate)),
                          f"{direction}_f32le_file": f"lane-{lane}-{direction}.f32le", f"{direction}_f32le_sha256": sha(pcm),
                          f"{direction}_f32le_frames": callbacks * block, f"{direction}_f32le_channels": 2})
        text = "".join(json.dumps({"lane": lane, "outer_index": j, "cycle_ns": 100 * j + 1, "frames": block, "sample_rate": rate, "rig_generation": 7,
                                    "start_ns": 100 * j + 2 + 10 * lane, "end_ns": 100 * j + 7 + 10 * lane, "realtime": True, "discontinuity": False, "since_cycle_entry_ns": 1 + 10 * lane, "start_mach_ns": 0, "end_mach_ns": 0,
                                    "before": {"gpu_blocks": paced(j), "fallback_blocks": 0, "dropouts": 0, "protected_cpu_blocks": 0, "live": True, "protected_audio": False}, "after": {"gpu_blocks": paced(j + 1), "fallback_blocks": 0, "dropouts": 0, "protected_cpu_blocks": 0, "live": True, "protected_audio": False}}) + "\n" for j in range(callbacks))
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


class _Patches:
    """Several mock patches entered and left together."""
    def __init__(self, *patches):
        self.patches = patches

    def __enter__(self):
        for patch in self.patches:
            patch.__enter__()

    def __exit__(self, *exc):
        for patch in reversed(self.patches):
            patch.__exit__(*exc)
        return False


class LaneEvidence(unittest.TestCase):
    def setUp(self):
        self.dir = Path(tempfile.mkdtemp(dir=Path(__file__).parent))
        self.addCleanup(lambda: shutil.rmtree(self.dir, ignore_errors=True))
        build(self.dir)
        self.manifest = json.loads((self.dir / "lane-evidence.json").read_text())

    def test_duplicate_fields_and_blank_records_are_refused(self):
        for owner, field in ((self.manifest, "callback_entry"), (self.manifest["lanes"][2], "callbacks")):
            path = self.dir / owner[field + "_file"]
            original = path.read_bytes()
            for extra in (b'"frames":4294967296,', b'"frames":128,', b'"frames":NaN,', b'\n', b' \t\n'):
                with self.subTest(field=field, extra=extra):
                    data = extra + original if extra.endswith(b'\n') else b'{' + extra + original[1:]
                    path.write_bytes(data)
                    owner[field + "_sha256"] = sha(data)
                    write(self.dir, self.manifest)
                    with self.assertRaises(tool.EvidenceError):
                        tool.check_manifest(self.dir)
            path.write_bytes(original)
            owner[field + "_sha256"] = sha(original)
            write(self.dir, self.manifest)
            tool.check_manifest(self.dir)

    def test_duplicate_manifest_and_nested_fields_are_refused(self):
        path = self.dir / "lane-evidence.json"
        original = path.read_bytes()
        for data in (b'{"sample_rate":0,' + original[1:],
                     original.replace(b'"processor_id":', b'"processor_id":0,"processor_id":', 1),
                     b'{"ignored":NaN,' + original[1:]):
            self.assertNotEqual(data, original)
            path.write_bytes(data)
            with self.assertRaises(tool.EvidenceError):
                tool.check_manifest(self.dir)

    def test_parser_failures_are_private(self):
        import contextlib
        import io
        lane = self.manifest["lanes"][0]
        for role in ("manifest", "callbacks"):
            for bad in (b'{"private":"\xff"}', b'{"private":' + b'1' * 10000 + b'}', b'[' * 10000 + b'!' + b']' * 10000):
                with self.subTest(role=role, prefix=bad[:12]):
                    if role == "manifest":
                        (self.dir / "lane-evidence.json").write_bytes(bad)
                    else:
                        path = self.dir / lane["callbacks_file"]
                        path.write_bytes(bad)
                        lane["callbacks_sha256"] = sha(bad)
                        write(self.dir, self.manifest)
                    err = io.StringIO()
                    with contextlib.redirect_stderr(err):
                        self.assertEqual(tool.main([str(self.dir)]), 2)
                    self.assertEqual(err.getvalue(), "inconsistent: invalid lane evidence JSON\n")

    def test_recursion_error_is_private_regardless_of_decoder_depth(self):
        # A valid 10,000-deep array parses on some Python builds. Trigger
        # the error at the decoder boundary instead of assuming a depth limit.
        with mock.patch.object(tool.json, "loads", side_effect=RecursionError("private")):
            with self.assertRaisesRegex(tool.EvidenceError, "^invalid lane evidence JSON$"):
                tool._evidence_json(b"{}")

    def test_unexpected_parser_errors_do_not_escape_cli(self):
        import contextlib
        import io

        for exc in (ValueError("private"), RecursionError("private")):
            err = io.StringIO()
            with self.subTest(error=type(exc)), mock.patch.object(tool, "check_manifest", side_effect=exc), \
                    contextlib.redirect_stderr(err):
                self.assertEqual(tool.main([str(self.dir)]), 2)
                self.assertEqual(err.getvalue(), "inconsistent: an input could not be read or is malformed\n")

    def test_gpu_counter_endpoints_with_continuous_delivery(self):
        lane = self.manifest["lanes"][1]
        path = self.dir / lane["callbacks_file"]
        rows = [json.loads(line) for line in path.read_bytes().splitlines()]
        for start in (0, 1, 2**63 - len(rows), 2**63 - len(rows) - 1):
            for index, row in enumerate(rows):
                row["before"]["gpu_blocks"] = start + index
                row["after"]["gpu_blocks"] = start + index + 1
            data = b''.join(json.dumps(row).encode() + b'\n' for row in rows)
            path.write_bytes(data)
            lane.update(initial_gpu_blocks=start, final_gpu_blocks=start + len(rows), callbacks_sha256=sha(data))
            write(self.dir, self.manifest)
            with self.subTest(start=start):
                if start == 0 or start + len(rows) == 2**63:
                    with self.assertRaisesRegex(tool.EvidenceError, "gpu_blocks"):
                        tool.check_manifest(self.dir)
                else:
                    tool.check_manifest(self.dir)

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

    def test_repinned_callback_files_must_share_each_cycle(self):
        # Include an interior-only change: matching first/last bounds is insufficient.
        for which in range(5):
            for changed in ((0, 1, 2, 3), (1,)):
                build(self.dir)
                data = json.loads((self.dir / "lane-evidence.json").read_text())
                owner = data if which == 4 else data["lanes"][which]
                file_key, hash_key = (("callback_entry_file", "callback_entry_sha256") if which == 4
                                      else ("callbacks_file", "callbacks_sha256"))
                path = self.dir / owner[file_key]
                rows = [json.loads(line) for line in path.read_text().splitlines()]
                for index in changed:
                    rows[index]["cycle_ns"] += 100
                    if which == 4:
                        rows[index]["observed_entry_steady_ns"] += 100
                content = "".join(json.dumps(row) + "\n" for row in rows)
                path.write_text(content)
                owner[hash_key] = sha(content.encode())
                write(self.dir, data)
                with self.subTest(file=which, changed=changed), self.assertRaises(tool.EvidenceError):
                    tool.check_manifest(self.dir)

    def test_cycle_bounds_and_types_are_checked(self):
        for field in ("first_cycle_ns", "last_cycle_ns"):
            for value in (None, True, 1.0, 0, -1, 99):
                data = dict(self.manifest, **{field: value})
                if value is None:
                    del data[field]
                write(self.dir, data)
                with self.subTest(field=field, value=value), self.assertRaises(tool.EvidenceError):
                    tool.check_manifest(self.dir)
        for which in range(5):
            for value in (None, True, 1.0, 0, -1):
                build(self.dir)
                data = json.loads((self.dir / "lane-evidence.json").read_text())
                owner = data if which == 4 else data["lanes"][which]
                file_key, hash_key = (("callback_entry_file", "callback_entry_sha256") if which == 4
                                      else ("callbacks_file", "callbacks_sha256"))
                path = self.dir / owner[file_key]
                rows = [json.loads(line) for line in path.read_text().splitlines()]
                rows[0]["cycle_ns"] = value
                if value is None:
                    del rows[0]["cycle_ns"]
                content = "".join(json.dumps(row) + "\n" for row in rows)
                path.write_text(content)
                owner[hash_key] = sha(content.encode())
                write(self.dir, data)
                with self.subTest(file=which, value=value), self.assertRaises(tool.EvidenceError):
                    tool.check_manifest(self.dir)

    def test_window_identity_encodes_process_rate_and_cycle_bounds(self):
        for field, value in (("process_id", 42), ("sample_rate", 96000), ("window_id", "w-other")):
            data = json.loads(json.dumps(self.manifest))
            data[field] = value
            if field in ("process_id", "window_id"):
                for lane in data["lanes"]:
                    lane[field] = value
            write(self.dir, data)
            with self.subTest(field=field), self.assertRaisesRegex(tool.EvidenceError, "window_id"):
                tool.check_manifest(self.dir)

    def test_reencoded_window_bounds_must_match_the_entry_file(self):
        data = json.loads(json.dumps(self.manifest))
        data.update(first_cycle_ns=101, last_cycle_ns=104, window_id="w-1-48000-101-104")
        for lane in data["lanes"]:
            lane["window_id"] = data["window_id"]
        write(self.dir, data)
        with self.assertRaisesRegex(tool.EvidenceError, "cycle bounds differ"):
            tool.check_manifest(self.dir)

    def test_observed_entry_timestamp_must_equal_its_cycle(self):
        for value in (None, True, 2.0, 0, -1, 500):
            rows = [json.loads(line) for line in (self.dir / "callback-entry.jsonl").read_text().splitlines()]
            rows[1]["observed_entry_steady_ns"] = value
            if value is None:
                del rows[1]["observed_entry_steady_ns"]
            content = "".join(json.dumps(row) + "\n" for row in rows)
            (self.dir / "callback-entry.jsonl").write_text(content)
            write(self.dir, dict(self.manifest, callback_entry_sha256=sha(content.encode())))
            with self.subTest(value=value), self.assertRaises(tool.EvidenceError):
                tool.check_manifest(self.dir)

    def test_repinned_callback_shapes_match_the_window(self):
        for which in range(5):
            for field in (("frames",) if which == 4 else ("frames", "sample_rate")):
                for value in (None, True, 1.0, 0, -1, 2):
                    build(self.dir)
                    data = json.loads((self.dir / "lane-evidence.json").read_text())
                    owner = data if which == 4 else data["lanes"][which]
                    file_key, hash_key = (("callback_entry_file", "callback_entry_sha256") if which == 4
                                          else ("callbacks_file", "callbacks_sha256"))
                    path = self.dir / owner[file_key]
                    rows = [json.loads(line) for line in path.read_text().splitlines()]
                    rows[1][field] = value
                    if value is None:
                        del rows[1][field]
                    content = "".join(json.dumps(row) + "\n" for row in rows)
                    path.write_text(content)
                    owner[hash_key] = sha(content.encode())
                    write(self.dir, data)
                    with self.subTest(file=which, field=field, value=value), self.assertRaises(tool.EvidenceError):
                        tool.check_manifest(self.dir)

    def test_manifest_and_lane_shapes_match_the_payload(self):
        for which in range(5):
            for field in (("frames",) if which == 4 else ("frames", "channels")):
                for value in (None, True, 1.0, 0, -1, 99):
                    data = json.loads(json.dumps(self.manifest))
                    owner = data if which == 4 else data["lanes"][which]
                    owner[field] = value
                    if value is None:
                        del owner[field]
                    write(self.dir, data)
                    with self.subTest(owner=which, field=field, value=value), self.assertRaises(tool.EvidenceError):
                        tool.check_manifest(self.dir)

    def test_lane_window_declarations_match_callback_rows(self):
        for index in range(4):
            for field, wrong in (("window_callbacks", 3), ("window_target", 3),
                                 ("initial_gpu_blocks", 2), ("final_gpu_blocks", 5)):
                for value in (None, True, 1.0, -1, wrong):
                    data = json.loads(json.dumps(self.manifest))
                    data["lanes"][index][field] = value
                    if value is None:
                        del data["lanes"][index][field]
                    write(self.dir, data)
                    with self.subTest(lane=index, field=field, value=value), self.assertRaises(tool.EvidenceError):
                        tool.check_manifest(self.dir)
        # A partial window can have a larger target; raw consistency does not grant qualification.
        data = json.loads(json.dumps(self.manifest))
        data["complete"] = False
        for lane in data["lanes"]:
            lane["window_target"] += 1
        write(self.dir, data)
        tool.check_manifest(self.dir)

    def test_targets_are_shared_and_complete_windows_reach_the_target(self):
        for index in range(4):
            for complete in (False, True):
                data = json.loads(json.dumps(self.manifest))
                data["complete"] = complete
                data["lanes"][index]["window_target"] += 1
                write(self.dir, data)
                with self.subTest(lane=index, complete=complete), self.assertRaises(tool.EvidenceError):
                    tool.check_manifest(self.dir)
        data = json.loads(json.dumps(self.manifest))
        for lane in data["lanes"]:
            lane["window_target"] += 1
        write(self.dir, data)
        with self.assertRaises(tool.EvidenceError):
            tool.check_manifest(self.dir)
        data["complete"] = False
        write(self.dir, data)
        tool.check_manifest(self.dir)
        for value in (None, 1, "true", []):
            data["complete"] = value
            write(self.dir, data)
            with self.subTest(complete=value), self.assertRaises(tool.EvidenceError):
                tool.check_manifest(self.dir)

    def test_single_rig_matches_all_callback_generations(self):
        for index in range(4):
            for value in (8, None, True, 1.0, -1):
                for complete in (False, True):
                    build(self.dir)
                    data = json.loads((self.dir / "lane-evidence.json").read_text())
                    data["complete"] = complete
                    lane = data["lanes"][index]
                    path = self.dir / lane["callbacks_file"]
                    rows = [json.loads(line) for line in path.read_text().splitlines()]
                    rows[1]["rig_generation"] = value
                    content = "".join(json.dumps(row) + "\n" for row in rows)
                    path.write_text(content)
                    lane["callbacks_sha256"] = sha(content.encode())
                    write(self.dir, data)
                    with self.subTest(lane=index, value=value, complete=complete), self.assertRaises(tool.EvidenceError):
                        tool.check_manifest(self.dir)
                    if value == 8:
                        data["complete"] = False
                        lane["single_rig"] = False
                        write(self.dir, data)
                        tool.check_manifest(self.dir)

    def test_complete_delivery_counters_are_consistent_in_every_row(self):
        mutations = [("gpu_blocks", 0), ("gpu_blocks", 99), ("fallback_blocks", 1),
                     ("dropouts", 1), ("protected_cpu_blocks", 1), ("live", False),
                     ("protected_audio", True)]
        for index in range(4):
            for edge in ("before", "after"):
                for field, value in mutations:
                    build(self.dir)
                    data = json.loads((self.dir / "lane-evidence.json").read_text())
                    lane = data["lanes"][index]
                    path = self.dir / lane["callbacks_file"]
                    rows = [json.loads(line) for line in path.read_text().splitlines()]
                    rows[1][edge][field] = value
                    content = "".join(json.dumps(row) + "\n" for row in rows)
                    path.write_text(content)
                    lane["callbacks_sha256"] = sha(content.encode())
                    write(self.dir, data)
                    with self.subTest(lane=index, edge=edge, field=field, value=value), self.assertRaises(tool.EvidenceError):
                        tool.check_manifest(self.dir)
                    data["complete"] = False
                    write(self.dir, data)
                    tool.check_manifest(self.dir)

    def test_complete_delivery_allows_stable_cumulative_counters(self):
        data = json.loads(json.dumps(self.manifest))
        for lane in data["lanes"]:
            path = self.dir / lane["callbacks_file"]
            rows = [json.loads(line) for line in path.read_text().splitlines()]
            for row in rows:
                for edge in ("before", "after"):
                    for field in ("fallback_blocks", "dropouts", "protected_cpu_blocks"):
                        row[edge][field] = 10
                    row[edge]["gpu_blocks"] += 100
            content = "".join(json.dumps(row) + "\n" for row in rows)
            path.write_text(content)
            lane["callbacks_sha256"] = sha(content.encode())
            lane["initial_gpu_blocks"] += 100
            lane["final_gpu_blocks"] += 100
        write(self.dir, data)
        tool.check_manifest(self.dir)

    def test_lane_payloads_cannot_alias_other_lanes(self):
        for link in ("symlink", "hardlink"):
            for direction in ("input", "output"):
                with tempfile.TemporaryDirectory(dir=self.dir) as temporary:
                    directory = Path(temporary)
                    build(directory)
                    data = json.loads((directory / "lane-evidence.json").read_text())
                    for kind in ("wav", "f32le"):
                        key = f"{direction}_{kind}"
                        source = directory / data["lanes"][0][key + "_file"]
                        destination = directory / data["lanes"][1][key + "_file"]
                        destination.unlink()
                        if link == "symlink":
                            destination.symlink_to(source)
                        else:
                            os.link(source, destination)
                        data["lanes"][1][key + "_sha256"] = data["lanes"][0][key + "_sha256"]
                    write(directory, data)
                    with self.subTest(link=link, direction=direction), self.assertRaises(tool.EvidenceError):
                        tool.check_manifest(directory)

    def test_complete_gpu_delivery_matches_whole_model_quanta(self):
        for index in range(4):
            for total in (0, 3, 5):
                build(self.dir)
                data = json.loads((self.dir / "lane-evidence.json").read_text())
                lane = data["lanes"][index]
                path = self.dir / lane["callbacks_file"]
                rows = [json.loads(line) for line in path.read_text().splitlines()]
                for j, row in enumerate(rows):
                    row["before"]["gpu_blocks"] = 1 + min(j, total)
                    row["after"]["gpu_blocks"] = 1 + (min(j + 1, total) if j < 3 else total)
                content = "".join(json.dumps(row) + "\n" for row in rows)
                path.write_text(content)
                lane["callbacks_sha256"] = sha(content.encode())
                lane["final_gpu_blocks"] = 1 + total
                write(self.dir, data)
                with self.subTest(lane=index, total=total), self.assertRaises(tool.EvidenceError):
                    tool.check_manifest(self.dir)
        build(self.dir, block=127)
        with self.assertRaises(tool.EvidenceError):
            tool.check_manifest(self.dir)

    def repin(self, lane, direction, pcm):
        """Replace one lane payload (PCM and WAV both) and re-pin every digest consistently."""
        data = json.loads((self.dir / "lane-evidence.json").read_text())
        entry = data["lanes"][lane]
        (self.dir / entry[f"{direction}_f32le_file"]).write_bytes(pcm)
        (self.dir / entry[f"{direction}_wav_file"]).write_bytes(wav_of(pcm))
        entry[f"{direction}_f32le_sha256"] = sha(pcm)
        entry[f"{direction}_wav_sha256"] = sha(wav_of(pcm))
        if data["heard_lane_index"] == lane and direction == "output":
            point(data, lane)
        write(self.dir, data)

    def test_all_gpu_blocks_credited_to_the_first_callback_is_refused(self):
        for index in range(4):
            build(self.dir)
            data = json.loads((self.dir / "lane-evidence.json").read_text())
            lane = data["lanes"][index]
            path = self.dir / lane["callbacks_file"]
            rows = [json.loads(line) for line in path.read_text().splitlines()]
            total = rows[-1]["after"]["gpu_blocks"]
            for j, row in enumerate(rows):
                row["before"]["gpu_blocks"] = lane["initial_gpu_blocks"] if j == 0 else total
                row["after"]["gpu_blocks"] = total
            content = "".join(json.dumps(row) + "\n" for row in rows)
            path.write_text(content)
            lane["callbacks_sha256"] = sha(content.encode())
            write(self.dir, data)
            with self.subTest(lane=index), self.assertRaisesRegex(tool.EvidenceError, "pacing"):
                tool.check_manifest(self.dir)

    def set_steps(self, index, steps):
        """Rewrite one lane's GPU counter to deliver steps[j] blocks in callback j, counters continuous."""
        data = json.loads((self.dir / "lane-evidence.json").read_text())
        lane = data["lanes"][index]
        path = self.dir / lane["callbacks_file"]
        rows = [json.loads(line) for line in path.read_text().splitlines()]
        count = rows[0]["before"]["gpu_blocks"]
        for row, step in zip(rows, steps, strict=True):
            row["before"]["gpu_blocks"] = count
            count += step
            row["after"]["gpu_blocks"] = count
        content = "".join(json.dumps(row) + "\n" for row in rows)
        path.write_text(content)
        lane["callbacks_sha256"] = sha(content.encode())
        write(self.dir, data)
        return rows

    def steps_of(self, index):
        data = json.loads((self.dir / "lane-evidence.json").read_text())
        rows = [json.loads(line) for line in (self.dir / data["lanes"][index]["callbacks_file"]).read_text().splitlines()]
        return [row["after"]["gpu_blocks"] - row["before"]["gpu_blocks"] for row in rows]

    def test_clean_paced_captures_pass_at_every_rate_and_block(self):
        for rate in (44100, 48000, 96000):
            for block in (32, 64, 128):
                build(self.dir, heard=0, block=block, rate=rate)
                with self.subTest(rate=rate, block=block):
                    self.assertTrue(tool.check_manifest(self.dir, expected_heard_lane=0)["complete"])

    def test_two_deliveries_then_none_is_refused_on_every_lane(self):
        for block in (128, 64, 32):
            for index in range(4):
                build(self.dir, heard=0, block=block)
                period = 128 // block
                steps = self.steps_of(index)
                # Move the second delivery into the callback of the first, keeping every endpoint and the total.
                first, second = [i for i, step in enumerate(steps) if step][:2]
                steps[first] += 1
                steps[second] -= 1
                self.set_steps(index, steps)
                with self.subTest(block=block, lane=index), self.assertRaisesRegex(tool.EvidenceError, "pacing"):
                    tool.check_manifest(self.dir, expected_heard_lane=0)
                self.assertEqual(period, 128 // block)

    def test_legal_steps_that_break_the_cumulative_phase_are_refused(self):
        for rate, block in ((44100, 128), (48000, 64), (96000, 32), (96000, 128)):
            for mode in ("front_loaded", "back_loaded", "first", "last", "gap_burst"):
                build(self.dir, heard=0, block=block, rate=rate)
                steps = self.steps_of(1)
                total, count = sum(steps), len(steps)
                variants = {"front_loaded": sorted(steps, reverse=True), "back_loaded": sorted(steps),
                            "first": [total] + [0] * (count - 1), "last": [0] * (count - 1) + [total],
                            "gap_burst": steps[:128] + [0] * 127 + [sum(steps[128:256])] + steps[256:]}
                if variants[mode] == steps or len(variants[mode]) != count:
                    continue
                self.set_steps(1, variants[mode])
                with self.subTest(rate=rate, block=block, mode=mode), self.assertRaisesRegex(tool.EvidenceError, "pacing"):
                    tool.check_manifest(self.dir, expected_heard_lane=0)

    def test_a_complete_capture_has_the_recorders_whole_window(self):
        for callbacks in (1, 4, 511, 513):
            build(self.dir, callbacks=callbacks)
            with self.subTest(callbacks=callbacks), self.assertRaisesRegex(tool.EvidenceError, "callbacks"):
                tool.check_manifest(self.dir)

    def test_a_44100_capture_needs_588_callbacks(self):
        # A wholly consistent 44.1 kHz window (ids, rate, rows) whose only fault is 512 callbacks instead of 588.
        build(self.dir, heard=0, callbacks=512, rate=44100)
        with self.assertRaisesRegex(tool.EvidenceError, "has 588 callbacks, and this one does not"):
            tool.check_manifest(self.dir, expected_heard_lane=0)
        build(self.dir, heard=0, rate=44100)
        self.assertTrue(tool.check_manifest(self.dir, expected_heard_lane=0)["complete"])
        self.assertEqual(tool.CALLBACK_CAPACITY, {44100: 588, 48000: 512, 96000: 512})

    def test_one_declared_fixture_frame_cannot_supply_the_recorded_frames(self):
        for declared in (1, 65536, 65536 + 2):
            build(self.dir)
            data = json.loads((self.dir / "lane-evidence.json").read_text())
            data["fixture_frames"] = declared
            write(self.dir, data)
            with self.subTest(declared=declared), self.assertRaisesRegex(tool.EvidenceError, "fixture"):
                tool.check_manifest(self.dir)
        build(self.dir)
        data = json.loads((self.dir / "lane-evidence.json").read_text())
        for key in ("fixture_sha256", "fixture_frames"):
            bad = dict(data)
            del bad[key]
            write(self.dir, bad)
            with self.subTest(missing=key), self.assertRaises(tool.EvidenceError):
                tool.check_manifest(self.dir)

    def test_lane_one_input_copied_into_lane_zero_is_refused(self):
        build(self.dir)
        self.repin(0, "input", (self.dir / "lane-1-input.f32le").read_bytes())
        with self.assertRaisesRegex(tool.EvidenceError, "lane 1 input is not"):
            tool.check_manifest(self.dir)

    def test_each_lane_input_is_its_own_transform_of_the_fixture(self):
        for lane in (1, 2, 3):
            build(self.dir)
            wrong = (self.dir / f"lane-{lane % 3 + 1}-input.f32le").read_bytes()
            self.repin(lane, "input", wrong)
            with self.subTest(lane=lane), self.assertRaisesRegex(tool.EvidenceError, f"lane {lane} input is not"):
                tool.check_manifest(self.dir)

    def test_the_recorders_paths_are_required(self):
        for field, value in (("path_offset_frames", 0), ("path_gain", 1.0), ("path_offset_frames", None)):
            build(self.dir)
            data = json.loads((self.dir / "lane-evidence.json").read_text())
            data["lanes"][1][field] = value
            write(self.dir, data)
            with self.subTest(field=field, value=value), self.assertRaises(tool.EvidenceError):
                tool.check_manifest(self.dir)

    def test_a_nan_sample_in_matching_wav_and_pcm_is_refused(self):
        for direction, lane in (("output", 0), ("output", 3), ("input", 2)):
            build(self.dir)
            pcm = bytearray((self.dir / f"lane-{lane}-{direction}.f32le").read_bytes())
            pcm[4000:4004] = struct.pack("<f", float("nan"))
            self.repin(lane, direction, bytes(pcm))
            with self.subTest(direction=direction, lane=lane), self.assertRaisesRegex(tool.EvidenceError, "NaN or infinite"):
                tool.check_manifest(self.dir)
        build(self.dir)
        pcm = bytearray((self.dir / "lane-1-output.f32le").read_bytes())
        pcm[0:4] = struct.pack("<f", float("inf"))
        self.repin(1, "output", bytes(pcm))
        with self.assertRaises(tool.EvidenceError):
            tool.check_manifest(self.dir)

    def fixture_file(self, fixture_bytes=None, rate=48000, heard=2):
        """A fixture file whose digest the manifest names, so that only what is compared can fail."""
        fixture = self.dir.parent / (self.dir.name + "-fixture.wav")
        self.addCleanup(lambda: fixture.unlink() if fixture.exists() else None)
        content = wav_of(payloads(512 * 128)[0] if fixture_bytes is None else fixture_bytes, rate)
        fixture.write_bytes(content)
        data = json.loads((self.dir / "lane-evidence.json").read_text())
        data["fixture_sha256"] = sha(content)
        write(self.dir, data)
        return fixture

    def test_the_fixture_file_is_compared_when_it_is_given(self):
        build(self.dir)
        fixture = self.fixture_file()
        tool.check_manifest(self.dir, fixture_path=fixture)
        fixture.write_bytes(fixture.read_bytes() + b"\0")
        with self.assertRaisesRegex(tool.EvidenceError, "not the one the manifest names"):
            tool.check_manifest(self.dir, fixture_path=fixture)

    def test_the_fixture_rate_and_length_must_match_the_manifest(self):
        build(self.dir)
        fixture = self.fixture_file(rate=44100)
        with self.assertRaisesRegex(tool.EvidenceError, "rate or length differs"):
            tool.check_manifest(self.dir, fixture_path=fixture)
        longer = payloads(512 * 128)[0] + struct.pack("<2f", 0.25, 0.5) * 7
        fixture = self.fixture_file(longer)
        with self.assertRaisesRegex(tool.EvidenceError, "rate or length differs"):
            tool.check_manifest(self.dir, fixture_path=fixture)

    def test_every_lane_is_compared_over_its_whole_window_with_the_fixture(self):
        for lane in range(4):
            build(self.dir)
            fixture = self.fixture_file()
            tool.check_manifest(self.dir, fixture_path=fixture)
            pcm = bytearray((self.dir / f"lane-{lane}-input.f32le").read_bytes())
            # Lane 0: its first sample, which no shifted lane reads, so only lane 0's own comparison with the fixture can
            # see it. Lanes 1-3: the final sample, which the shifted prefix never reads.
            where = slice(0, 4) if lane == 0 else slice(-4, None)
            value = struct.unpack("<f", pcm[where])[0]
            pcm[where] = struct.pack("<f", value + 0.015625)
            self.repin(lane, "input", bytes(pcm))
            with self.subTest(lane=lane):
                tool.check_manifest(self.dir)  # without the file these samples are not compared
                with self.assertRaisesRegex(tool.EvidenceError, "input is not"):
                    tool.check_manifest(self.dir, fixture_path=fixture)

    def test_inputs_that_carry_no_signal_are_refused(self):
        build(self.dir)
        for lane in range(4):
            self.repin(lane, "input", bytes(len((self.dir / f"lane-{lane}-input.f32le").read_bytes())))
        with self.assertRaisesRegex(tool.EvidenceError, "silent"):
            tool.check_manifest(self.dir)

    def test_a_fixture_longer_than_the_native_loader_reads_is_refused(self):
        for declared in (2 ** 63, 2 ** 32, tool.MAX_FIXTURE_FRAMES + 1):
            build(self.dir)
            data = json.loads((self.dir / "lane-evidence.json").read_text())
            data["fixture_frames"] = declared
            write(self.dir, data)
            with self.subTest(declared=declared), self.assertRaisesRegex(tool.EvidenceError, "256 MiB"):
                tool.check_manifest(self.dir)

    def test_zero_one_one_zero_at_48k_64_is_refused_though_every_prefix_is_in_bounds(self):
        for lane in range(4):
            build(self.dir, heard=0, block=64)
            steps = self.steps_of(lane)
            self.assertEqual(steps[:4], [0, 1, 0, 1])
            self.set_steps(lane, [0, 1, 1, 0] + steps[4:])
            with self.subTest(lane=lane), self.assertRaisesRegex(tool.EvidenceError, "pacing"):
                tool.check_manifest(self.dir, expected_heard_lane=0)

    def test_zero_one_one_zero_then_254_zero_one_is_refused(self):
        # Every step is floor or ceil of 1/2 and every independent prefix bound holds, but no one phase explains it.
        for lane in range(4):
            build(self.dir, heard=0, block=64)
            self.set_steps(lane, [0, 1, 1, 0] + [0, 1] * 254)
            self.assertEqual(sum(self.steps_of(lane)), 256)
            with self.subTest(lane=lane), self.assertRaisesRegex(tool.EvidenceError, "pacing"):
                tool.check_manifest(self.dir, expected_heard_lane=0)

    def test_a_valid_nonzero_starting_phase_passes(self):
        # delivered(k) = floor((p + k * S) / Q) for one p in [0, Q): the same total as phase 0, a different schedule.
        for rate, block in ((48000, 64), (44100, 128), (96000, 128), (96000, 32), (48000, 32)):
            numerator, denominator = block * 48000, rate * 128
            for phase in (denominator // 2, denominator * 7 // 10, denominator - 1):
                build(self.dir, heard=0, block=block, rate=rate)
                count = len(self.steps_of(0))
                counts = [(phase + k * numerator) // denominator for k in range(count + 1)]
                steps = [counts[k + 1] - counts[k] for k in range(count)]
                for lane in range(4):
                    self.set_steps(lane, steps)
                with self.subTest(rate=rate, block=block, phase=phase):
                    self.assertTrue(tool.check_manifest(self.dir, expected_heard_lane=0)["complete"])

    def test_the_added_latency_is_the_a2_delay_contract_and_nothing_else(self):
        import verify_live_host_receipt as receipt
        self.assertEqual(tool.A2_ADDED_LATENCY, {rate: receipt.A2_ADDED_LATENCY[rate] for rate in (44100, 48000, 96000)})
        self.assertEqual(tool.A2_ADDED_LATENCY, {44100: 706, 48000: 768, 96000: 1536})
        # Legal delivery throughout, with no burst: only one lane's declared latency changes, at every rate.
        for rate in (44100, 48000, 96000):
            expected = tool.A2_ADDED_LATENCY[rate]
            build(self.dir, heard=0, rate=rate)
            good = json.loads((self.dir / "lane-evidence.json").read_text())
            self.assertTrue(tool.check_manifest(self.dir, expected_heard_lane=0)["complete"])
            values = [float(expected), True, False, str(expected), None, {}, [], expected - 1, expected + 1, -expected,
                      -1, 0, 65536, expected * 2 ** 32]
            for lane in (0, 1, 2, 3):
                for value in values + ["missing"]:
                    data = json.loads(json.dumps(good))
                    if value == "missing":
                        del data["lanes"][lane]["added_latency_samples"]
                    else:
                        data["lanes"][lane]["added_latency_samples"] = value
                    write(self.dir, data)
                    with self.subTest(rate=rate, lane=lane, value=value), \
                            self.assertRaisesRegex(tool.EvidenceError, "added_latency_samples"):
                        tool.check_manifest(self.dir, expected_heard_lane=0)

    def test_each_rate_has_its_own_added_latency(self):
        for rate in (44100, 96000):
            build(self.dir, heard=0, rate=rate)
            self.assertTrue(tool.check_manifest(self.dir, expected_heard_lane=0)["complete"])
            data = json.loads((self.dir / "lane-evidence.json").read_text())
            data["lanes"][3]["added_latency_samples"] = tool.A2_ADDED_LATENCY[48000]
            write(self.dir, data)
            with self.subTest(rate=rate), self.assertRaisesRegex(tool.EvidenceError, "added_latency_samples"):
                tool.check_manifest(self.dir, expected_heard_lane=0)

    def read_with(self, reported_size, available, limit=None, role="the fixture"):
        """Run read_exact_bounded on a fake descriptor that reports one size and can supply `available` bytes,
        recording every read request. Returns (requests, bytes or the error raised)."""
        requests, position = [], [0]

        def fake_read(fd, count):
            requests.append(count)
            chunk = min(count, 65536, available - position[0])
            position[0] += chunk
            return bytes(chunk)

        with mock.patch.object(tool.os, "fstat", lambda fd: mock.Mock(st_size=reported_size)), \
                mock.patch.object(tool.os, "read", fake_read):
            try:
                return requests, tool.read_exact_bounded(3, tool.MAX_FIXTURE_BYTES if limit is None else limit, role)
            except ValueError as error:
                return requests, error

    def test_an_oversize_observed_size_is_refused_without_reading(self):
        for size in (tool.MAX_FIXTURE_BYTES + 1, 2 ** 40):
            requests, outcome = self.read_with(size, 10)
            with self.subTest(size=size):
                self.assertIsInstance(outcome, ValueError)
                self.assertEqual(str(outcome), "the fixture is too large or changed while reading")
                self.assertEqual(requests, [])

    def test_more_bytes_than_observed_are_refused_even_at_the_cap(self):
        requests, outcome = self.read_with(tool.MAX_FIXTURE_BYTES, tool.MAX_FIXTURE_BYTES + 1)
        self.assertIsInstance(outcome, ValueError)
        self.assertEqual(requests[0], tool.MAX_FIXTURE_BYTES + 1)

    def test_a_file_that_grew_or_shrank_within_the_cap_is_refused(self):
        for reported, available in ((268435455, 268435456), (299999, 300000), (300001, 300000), (300000, 299999), (300000, 1),
                                    (300000, 300001), (300000, 10 ** 6)):
            requests, outcome = self.read_with(reported, available)
            with self.subTest(reported=reported, available=available):
                self.assertIsInstance(outcome, ValueError)
                self.assertEqual(str(outcome), "the fixture is too large or changed while reading")
                self.assertEqual(requests[0], reported + 1)
        requests, outcome = self.read_with(300000, 300000)
        self.assertEqual(outcome, bytes(300000))

    def test_a_read_never_asks_for_more_than_one_byte_past_the_observed_size(self):
        requests, _ = self.read_with(300000, 10 ** 6)
        taken = 0
        for request in requests:
            self.assertEqual(request, 300001 - taken)  # always the remainder of size + 1, never more
            taken += min(request, 65536)

    def test_failures_name_the_role_and_never_a_path_or_value(self):
        for role in ("the fixture", "evidence file", "lane evidence"):
            _, outcome = self.read_with(10, 11, role=role)
            self.assertEqual(str(outcome), f"{role} is too large or changed while reading")
        _, outcome = self.read_with(11, 10, limit=10, role="evidence file")
        self.assertEqual(str(outcome), "evidence file is too large or changed while reading")

    def test_the_evidence_read_is_bounded_and_exact(self):
        build(self.dir)
        with mock.patch.object(tool, "MAX_EVIDENCE_BYTES", 100):
            with self.assertRaisesRegex(tool.EvidenceError, "is too large or changed while reading"):
                tool.check_manifest(self.dir)
        real_fstat = tool.os.fstat

        def grown(fd):
            info = real_fstat(fd)
            return mock.Mock(st_size=info.st_size - 1, st_mode=info.st_mode)

        with mock.patch.object(tool.os, "fstat", grown):
            with self.assertRaisesRegex(tool.EvidenceError, "is too large or changed while reading"):
                tool.check_manifest(self.dir)

    def test_the_fixture_file_size_is_capped_like_the_native_loader(self):
        import tempfile as temp
        limit = tool.MAX_FIXTURE_BYTES
        self.assertEqual(limit, 268435456)
        frames = 512 * 128 + 3
        pcm = array("f")
        pcm.frombytes(payloads(512 * 128)[0])
        body = struct.pack(f"<{frames * 2}h", *[int(value * 32768) for value in pcm])
        head = b"WAVEfmt " + struct.pack("<IHHIIHH", 16, 1, 2, 48000, 192000, 4, 16) + b"data" + struct.pack("<I", len(body)) + body
        padding = limit - (12 + len(head) - 4 + 8)
        self.assertEqual(padding % 2, 0)
        content = b"RIFF" + struct.pack("<I", 0) + head + b"JUNK" + struct.pack("<I", padding) + bytes(padding)
        self.assertEqual(len(content), limit)
        build(self.dir)
        folder = Path(temp.mkdtemp())
        self.addCleanup(lambda: shutil.rmtree(folder, ignore_errors=True))
        fixture = folder / "fixture.wav"
        for size, accepted in ((limit, True), (limit + 1, False)):
            data = content + bytes(size - limit)
            fixture.write_bytes(data)
            manifest = json.loads((self.dir / "lane-evidence.json").read_text())
            manifest["fixture_sha256"] = sha(data)
            write(self.dir, manifest)
            with self.subTest(size=size):
                if accepted:
                    self.assertTrue(tool.check_manifest(self.dir, fixture_path=fixture)["complete"])
                else:
                    with self.assertRaisesRegex(tool.EvidenceError, "too large or changed while reading"):
                        tool.check_manifest(self.dir, fixture_path=fixture)

    def test_complete_requires_realtime_continuous_callbacks(self):
        for index in range(4):
            for field, value in (("realtime", False), ("discontinuity", True), ("realtime", 1), ("discontinuity", 0)):
                build(self.dir)
                data = json.loads((self.dir / "lane-evidence.json").read_text())
                lane = data["lanes"][index]
                path = self.dir / lane["callbacks_file"]
                rows = [json.loads(line) for line in path.read_text().splitlines()]
                rows[1][field] = value
                content = "".join(json.dumps(row) + "\n" for row in rows)
                path.write_text(content)
                lane["callbacks_sha256"] = sha(content.encode())
                write(self.dir, data)
                with self.subTest(lane=index, field=field, value=value), self.assertRaises(tool.EvidenceError):
                    tool.check_manifest(self.dir)
                data["complete"] = False
                write(self.dir, data)
                tool.check_manifest(self.dir)

    def test_complete_requires_ordered_nested_timing(self):
        for owner in range(5):
            cases = [("outer_exit_steady_ns", 0), ("outer_exit_steady_ns", 202)] if owner == 4 else [
                ("start_ns", 0), ("end_ns", None), ("start_ns", 100), ("end_ns", 100),
                ("end_ns", 192), ("start_ns", 102 if owner else 200)]
            for field, value in cases:
                build(self.dir)
                data = json.loads((self.dir / "lane-evidence.json").read_text())
                target = data if owner == 4 else data["lanes"][owner]
                key = "callback_entry" if owner == 4 else "callbacks"
                path = self.dir / target[key + "_file"]
                rows = [json.loads(line) for line in path.read_text().splitlines()]
                rows[1][field] = value
                content = "".join(json.dumps(row) + "\n" for row in rows)
                path.write_text(content)
                target[key + "_sha256"] = sha(content.encode())
                write(self.dir, data)
                with self.subTest(owner=owner, field=field, value=value), self.assertRaises(tool.EvidenceError):
                    tool.check_manifest(self.dir)
        for cycle in (1, 0):
            build(self.dir)
            data = json.loads((self.dir / "lane-evidence.json").read_text())
            for target, key in [(data, "callback_entry")] + [(lane, "callbacks") for lane in data["lanes"]]:
                path = self.dir / target[key + "_file"]
                rows = [json.loads(line) for line in path.read_text().splitlines()]
                rows[1]["cycle_ns"] = cycle
                if key == "callback_entry":
                    rows[1]["observed_entry_steady_ns"] = cycle
                content = "".join(json.dumps(row) + "\n" for row in rows)
                path.write_text(content)
                target[key + "_sha256"] = sha(content.encode())
            write(self.dir, data)
            with self.subTest(cycle=cycle), self.assertRaises(tool.EvidenceError):
                tool.check_manifest(self.dir)

    def test_complete_mach_intervals_match_the_outer_window(self):
        for owner in range(5):
            fields = ("observed_entry_mach_ticks", "outer_exit_mach_ticks") if owner == 4 else ("start_mach_ticks", "end_mach_ticks")
            for field in fields:
                for value in (0, 999):
                    build(self.dir)
                    data = json.loads((self.dir / "lane-evidence.json").read_text())
                    data["clock"] = {"mach_timebase_numer": 1, "mach_timebase_denom": 1}
                    for index, target, key in [(4, data, "callback_entry")] + [(i, lane, "callbacks") for i, lane in enumerate(data["lanes"])]:
                        path = self.dir / target[key + "_file"]
                        rows = [json.loads(line) for line in path.read_text().splitlines()]
                        for row in rows:
                            if index == 4:
                                row["observed_entry_mach_ticks"] = row["cycle_ns"]
                                row["outer_exit_mach_ticks"] = row["outer_exit_steady_ns"]
                            else:
                                row["start_mach_ticks"] = row["start_ns"]
                                row["end_mach_ticks"] = row["end_ns"]
                                row["start_mach_ns"] = row["start_ns"]
                                row["end_mach_ns"] = row["end_ns"]
                        if index == owner:
                            rows[1][field] = value
                        content = "".join(json.dumps(row) + "\n" for row in rows)
                        path.write_text(content)
                        target[key + "_sha256"] = sha(content.encode())
                    write(self.dir, data)
                    with self.subTest(owner=owner, field=field, value=value), self.assertRaises(tool.EvidenceError):
                        tool.check_manifest(self.dir)

    def mach_capture(self, numer=1, denom=1, offset=0, last_exit_extra=0):
        """A Mach-clocked capture: every tick is the steady reading plus `offset`, nanoseconds are converted with the
        timebase, and the last outer exit can be pushed past what the lane intervals need."""
        build(self.dir, heard=0)
        data = json.loads((self.dir / "lane-evidence.json").read_text())
        data["clock"] = {"mach_timebase_numer": numer, "mach_timebase_denom": denom}
        for index, target, key in [(4, data, "callback_entry")] + [(i, lane, "callbacks") for i, lane in enumerate(data["lanes"])]:
            path = self.dir / target[key + "_file"]
            rows = [json.loads(line) for line in path.read_text().splitlines()]
            for row in rows:
                if index == 4:
                    row["observed_entry_mach_ticks"] = row["cycle_ns"] + offset
                    row["outer_exit_mach_ticks"] = row["outer_exit_steady_ns"] + offset
                else:
                    row["start_mach_ticks"] = row["start_ns"] + offset
                    row["end_mach_ticks"] = row["end_ns"] + offset
                    row["start_mach_ns"] = row["start_mach_ticks"] * numer // denom
                    row["end_mach_ns"] = row["end_mach_ticks"] * numer // denom
            if index == 4:
                rows[-1]["outer_exit_mach_ticks"] += last_exit_extra
            content = "".join(json.dumps(row) + "\n" for row in rows)
            path.write_text(content)
            target[key + "_sha256"] = sha(content.encode())
        write(self.dir, data)
        return data

    def test_mach_readings_are_unsigned_64_bit(self):
        last_exit = 100 * 511 + 91
        offset = tool.MACH_TICKS_MAX - last_exit
        self.mach_capture(offset=offset)
        self.assertTrue(tool.check_manifest(self.dir, expected_heard_lane=0)["complete"])  # the last exit is exactly 2**64 - 1
        self.mach_capture(offset=offset, last_exit_extra=1)
        with self.assertRaisesRegex(tool.EvidenceError, "outer_exit_mach_ticks must be a whole number"):
            tool.check_manifest(self.dir, expected_heard_lane=0)
        self.mach_capture(offset=offset, last_exit_extra=2 ** 70)
        with self.assertRaisesRegex(tool.EvidenceError, "outer_exit_mach_ticks must be a whole number"):
            tool.check_manifest(self.dir, expected_heard_lane=0)

    def test_the_mach_timebase_is_unsigned_32_bit(self):
        limit = tool.MACH_TIMEBASE_MAX
        self.assertEqual(limit, 2 ** 32 - 1)
        for numer, denom, accepted in ((limit, 1, True), (1, limit, True), (limit, limit, True),
                                       (limit + 1, 1, False), (1, limit + 1, False), (2 ** 40, 2 ** 40, False)):
            self.mach_capture(numer=numer, denom=denom)
            with self.subTest(numer=numer, denom=denom):
                if accepted:
                    self.assertTrue(tool.check_manifest(self.dir, expected_heard_lane=0)["complete"])
                else:
                    with self.assertRaisesRegex(tool.EvidenceError, "Mach timebase .* must be a whole number"):
                        tool.check_manifest(self.dir, expected_heard_lane=0)

    def set_rig_generation(self, lane, value):
        data = json.loads((self.dir / "lane-evidence.json").read_text())
        path = self.dir / data["lanes"][lane]["callbacks_file"]
        rows = [json.loads(line) for line in path.read_text().splitlines()]
        for row in rows:
            row["rig_generation"] = value
        content = "".join(json.dumps(row) + "\n" for row in rows)
        path.write_text(content)
        data["lanes"][lane]["callbacks_sha256"] = sha(content.encode())
        write(self.dir, data)

    def test_rig_generation_is_unsigned_64_bit(self):
        for lane in range(4):
            build(self.dir, heard=0)
            self.set_rig_generation(lane, 2 ** 64 - 1)
            self.assertTrue(tool.check_manifest(self.dir, expected_heard_lane=0)["complete"])
            for value in (0, 2 ** 64, 2 ** 64 + 5, 2 ** 200, -1):
                self.set_rig_generation(lane, value)
                with self.subTest(lane=lane, value=value), self.assertRaisesRegex(tool.EvidenceError, "rig_generation must be a whole number"):
                    tool.check_manifest(self.dir, expected_heard_lane=0)

    def test_every_count_and_id_field_stops_at_unsigned_64_bit(self):
        for key in ("callback_count", "frames", "process_id", "first_cycle_ns", "last_cycle_ns", "first_outer_index"):
            build(self.dir, heard=0)
            data = json.loads((self.dir / "lane-evidence.json").read_text())
            data[key] = 2 ** 64
            write(self.dir, data)
            with self.subTest(key=key), self.assertRaisesRegex(tool.EvidenceError, "must be a whole number within its native range"):
                tool.check_manifest(self.dir, expected_heard_lane=0)

    def test_a_supplied_value_is_never_echoed_in_a_message(self):
        canaries = ["CANARY-VALUE-91c2", 2 ** 64 + 987654321, -424242424242, 3.14159265, [7, "CANARY-VALUE-91c2"], {"k": "CANARY-VALUE-91c2"}]
        manifest_fields = ("callback_count", "frames", "process_id", "first_cycle_ns", "last_cycle_ns", "block_size", "sample_rate",
                           "heard_lane_index", "fixture_frames", "first_outer_index", "last_outer_index")
        lane_fields = ("processor_id", "process_id", "frames", "initial_gpu_blocks", "final_gpu_blocks", "window_callbacks",
                       "window_target", "path_offset_frames", "added_latency_samples", "output_f32le_frames")
        for canary in canaries:
            needles = [str(canary)] + ([str(canary[1])] if isinstance(canary, list) else []) + ([canary["k"]] if isinstance(canary, dict) else [])
            for target, fields in (("manifest", manifest_fields), ("lane", lane_fields)):
                for field in fields:
                    build(self.dir, heard=0)
                    data = json.loads((self.dir / "lane-evidence.json").read_text())
                    (data if target == "manifest" else data["lanes"][2])[field] = canary
                    write(self.dir, data)
                    try:
                        tool.check_manifest(self.dir, expected_heard_lane=0)
                    except tool.EvidenceError as error:
                        with self.subTest(field=field, canary=canary):
                            for needle in needles:
                                self.assertNotIn(needle, str(error))
                    except (KeyError, TypeError):
                        pass  # reported by main() as a fixed line, never with the value
                    else:
                        self.fail(f"{field}={canary!r} was accepted")
        self.set_rig_generation(1, "CANARY-VALUE-91c2")
        with self.assertRaises(tool.EvidenceError) as raised:
            tool.check_manifest(self.dir, expected_heard_lane=0)
        self.assertNotIn("CANARY", str(raised.exception))

    def test_converted_mach_nanoseconds_fit_unsigned_64_bit(self):
        # 3/2 turns 12297829382473034410 ticks into exactly 2**64 - 1 ns, and one tick more into 2**64.
        top = 12297829382473034410
        self.assertEqual(top * 3 // 2, tool.UINT64_MAX)
        offset = top - (100 * 511 + 91)
        self.mach_capture(numer=3, denom=2, offset=offset)
        self.assertTrue(tool.check_manifest(self.dir, expected_heard_lane=0)["complete"])
        self.mach_capture(numer=3, denom=2, offset=offset, last_exit_extra=1)
        self.assertEqual((top + 1) * 3 // 2, 2 ** 64)
        self.assertLess(top + 1, 2 ** 64)  # the tick itself is a legal uint64; only its conversion overflows
        with self.assertRaisesRegex(tool.EvidenceError, "converted Mach outer reading exceeds"):
            tool.check_manifest(self.dir, expected_heard_lane=0)

    def test_process_and_processor_ids_are_unsigned_32_bit(self):
        top = 2 ** 32 - 1
        build(self.dir, heard=0, process=top, processor_base=top - 4)
        self.assertTrue(tool.check_manifest(self.dir, expected_heard_lane=0)["complete"])
        build(self.dir, heard=0, process=top + 1)
        with self.assertRaisesRegex(tool.EvidenceError, "^process_id must be a whole number"):
            tool.check_manifest(self.dir, expected_heard_lane=0)
        build(self.dir, heard=0, processor_base=top - 3)  # lane 3 is 2**32
        with self.assertRaisesRegex(tool.EvidenceError, "lane 3 processor_id must be a whole number"):
            tool.check_manifest(self.dir, expected_heard_lane=0)
        build(self.dir, heard=0)
        data = json.loads((self.dir / "lane-evidence.json").read_text())
        data["lanes"][1]["process_id"] = top + 1
        write(self.dir, data)
        with self.assertRaisesRegex(tool.EvidenceError, "lane 1 process_id must be a whole number"):
            tool.check_manifest(self.dir, expected_heard_lane=0)

    def test_sample_rate_block_size_and_row_frames_are_unsigned_32_bit(self):
        for field, regex in (("sample_rate", "sample_rate must be a whole number"), ("block_size", "block_size must be a whole number")):
            build(self.dir, heard=0)
            data = json.loads((self.dir / "lane-evidence.json").read_text())
            data[field] = 2 ** 32
            write(self.dir, data)
            with self.subTest(field=field), self.assertRaisesRegex(tool.EvidenceError, regex):
                tool.check_manifest(self.dir, expected_heard_lane=0)
        for key in ("frames", "sample_rate"):
            build(self.dir, heard=0)
            data = json.loads((self.dir / "lane-evidence.json").read_text())
            path = self.dir / data["lanes"][0]["callbacks_file"]
            rows = [json.loads(line) for line in path.read_text().splitlines()]
            rows[3][key] = 2 ** 32
            content = "".join(json.dumps(row) + "\n" for row in rows)
            path.write_text(content)
            data["lanes"][0]["callbacks_sha256"] = sha(content.encode())
            write(self.dir, data)
            with self.subTest(row=key), self.assertRaisesRegex(tool.EvidenceError, f"callbacks {key} must be a whole number"):
                tool.check_manifest(self.dir, expected_heard_lane=0)

    def fixture_fstat_patch(self, fixture, sizes):
        """Patch fstat so that the fixture's descriptor reports `sizes` in turn (the last one repeats); others are real."""
        real_open, real_fstat, real_close, fixture_fds, calls = tool.os.open, tool.os.fstat, tool.os.close, set(), []

        def opening(path, flags, *more):
            fd = real_open(path, flags, *more)
            if Path(path) == Path(fixture):
                fixture_fds.add(fd)
            return fd

        def closing(fd):
            fixture_fds.discard(fd)  # descriptor numbers are reused; only the open fixture is special
            return real_close(fd)

        def statting(fd):
            if fd not in fixture_fds:
                return real_fstat(fd)
            calls.append(fd)
            return mock.Mock(st_size=sizes[min(len(calls), len(sizes)) - 1])

        return calls, _Patches(mock.patch.object(tool.os, "open", opening), mock.patch.object(tool.os, "close", closing)), \
            mock.patch.object(tool.os, "fstat", statting)

    def test_the_fixture_size_is_observed_once_and_that_value_decides(self):
        build(self.dir)
        fixture = self.fixture_file()
        real_size = fixture.stat().st_size
        self.assertEqual(real_size, 524356)
        for first, second in ((real_size, real_size + 1), (real_size + 1, real_size), (real_size - 1, real_size),
                              (268435457, real_size), (real_size, 268435457)):
            calls, opening, statting = self.fixture_fstat_patch(fixture, [first, second])
            with opening, statting, self.subTest(first=first, second=second):
                if first == real_size:
                    self.assertTrue(tool.check_manifest(self.dir, fixture_path=fixture)["complete"])
                else:
                    with self.assertRaises(tool.EvidenceError):
                        tool.check_manifest(self.dir, fixture_path=fixture)
                self.assertEqual(len(calls), 1)  # a second look at the size would be a second opinion

    def test_an_empty_fixture_is_refused_by_the_shared_reader(self):
        empty = self.dir / "empty.wav"
        empty.write_bytes(b"")
        with self.assertRaisesRegex(tool.EvidenceError, "smaller than its minimum size"):
            tool._read_fixture(empty)
        fd = os.open(empty, os.O_RDONLY)
        try:
            self.assertEqual(tool.read_exact_bounded(fd, 10, "role"), b"")
        finally:
            os.close(fd)

    def test_the_fixture_caller_enforces_the_exact_length(self):
        build(self.dir)
        fixture = self.fixture_file()
        size = fixture.stat().st_size
        for reported in (size - 1, size + 1, 1):
            calls, opening, statting = self.fixture_fstat_patch(fixture, [reported])
            with opening, statting, self.subTest(reported=reported), self.assertRaisesRegex(tool.EvidenceError, "changed while reading"):
                tool._read_fixture(fixture)

    def test_the_evidence_limit_is_64_mib_and_one_byte_more_is_refused_through_main(self):
        import contextlib
        import io
        self.assertEqual(tool.MAX_EVIDENCE_BYTES, 64 << 20)
        build(self.dir)
        manifest = (self.dir / "lane-evidence.json").read_bytes()
        for size, expected_code in ((tool.MAX_EVIDENCE_BYTES + 1, 2), (tool.MAX_EVIDENCE_BYTES, 0)):
            (self.dir / "lane-evidence.json").write_bytes(manifest + b" " * (size - len(manifest)))
            buffer = io.StringIO()
            with contextlib.redirect_stderr(buffer), contextlib.redirect_stdout(io.StringIO()):
                code = tool.main([str(self.dir)])
            with self.subTest(size=size):
                self.assertEqual(code, expected_code)
                if expected_code:
                    self.assertEqual(buffer.getvalue(), "inconsistent: lane evidence is too large or changed while reading\n")

    def test_an_open_failure_after_the_existence_check_names_only_the_role(self):
        canary = "/CANARY-PATH-4471/lane-evidence.json"
        build(self.dir)
        for errno_value, name in ((13, "denied"), (24, "too many open files")):
            with mock.patch.object(tool.os, "open", side_effect=OSError(errno_value, name, canary)):
                with self.subTest(errno=errno_value), self.assertRaises(tool.EvidenceError) as raised:
                    tool.check_manifest(self.dir)
            self.assertEqual(str(raised.exception), "lane evidence cannot be opened")
            self.assertNotIn("CANARY", str(raised.exception))

    def test_a_requested_lane_mismatch_never_echoes_either_lane(self):
        build(self.dir, heard=1)
        with self.assertRaises(tool.EvidenceError) as raised:
            tool.check_manifest(self.dir, expected_heard_lane=3)
        self.assertEqual(str(raised.exception), "heard_lane_index is not the requested lane")
        self.assertNotRegex(str(raised.exception), r"\d")

    def test_a_malformed_lane_argument_is_a_fixed_message_never_a_traceback_with_the_value(self):
        import contextlib
        import io
        build(self.dir)
        for argument in ("CANARY-ARG-5520", "-1", "2.0", " 2", "\u0662", "99999999999999999999999999999999999999999999999"):
            buffer = io.StringIO()
            with contextlib.redirect_stderr(buffer), contextlib.redirect_stdout(io.StringIO()):
                code = tool.main([str(self.dir), argument])
            with self.subTest(argument=argument):
                self.assertEqual(code, 2)
                self.assertNotIn("CANARY", buffer.getvalue())
                self.assertNotIn("Traceback", buffer.getvalue())
        for arguments in ([], [str(self.dir), "2", "CANARY-EXTRA"]):
            buffer = io.StringIO()
            with contextlib.redirect_stderr(buffer):
                self.assertEqual(tool.main(arguments), 2)
            self.assertNotIn("CANARY", buffer.getvalue())

    def mach_tick_capture(self, owner, field, value):
        """A capture with no Mach clock recorded, except that one tick key holds `value` in one row."""
        build(self.dir, heard=0)
        data = json.loads((self.dir / "lane-evidence.json").read_text())
        target, key = (data, "callback_entry") if owner == "entry" else (data["lanes"][1], "callbacks")
        path = self.dir / target[key + "_file"]
        rows = [json.loads(line) for line in path.read_text().splitlines()]
        rows[2][field] = value
        content = "".join(json.dumps(row) + "\n" for row in rows)
        path.write_text(content)
        target[key + "_sha256"] = sha(content.encode())
        write(self.dir, data)

    def test_an_absent_clock_accepts_only_absent_or_integer_zero_tick_keys(self):
        fields = (("entry", "observed_entry_mach_ticks"), ("entry", "outer_exit_mach_ticks"),
                  ("lane", "start_mach_ticks"), ("lane", "end_mach_ticks"))
        build(self.dir, heard=0)
        self.assertTrue(tool.check_manifest(self.dir, expected_heard_lane=0)["complete"])  # absent keys: a legitimate clock-less capture
        for owner, field in fields:
            self.mach_tick_capture(owner, field, 0)
            with self.subTest(field=field, value=0):
                self.assertTrue(tool.check_manifest(self.dir, expected_heard_lane=0)["complete"])
            for value in (False, 0.0, {}, [], None, ""):
                self.mach_tick_capture(owner, field, value)
                with self.subTest(field=field, value=value), self.assertRaisesRegex(tool.EvidenceError, "must be a whole number"):
                    tool.check_manifest(self.dir, expected_heard_lane=0)

    def test_a_tick_reading_without_a_timebase_is_refused_in_each_field(self):
        build(self.dir, heard=0)
        self.assertTrue(tool.check_manifest(self.dir, expected_heard_lane=0)["complete"])  # no clock at all is legitimate
        for owner, field in (("entry", "observed_entry_mach_ticks"), ("entry", "outer_exit_mach_ticks"),
                             ("lane", "start_mach_ticks"), ("lane", "end_mach_ticks")):
            self.mach_tick_capture(owner, field, 1)
            with self.subTest(field=field), self.assertRaisesRegex(tool.EvidenceError, "Mach readings require a positive timebase"):
                tool.check_manifest(self.dir, expected_heard_lane=0)

    def test_a_partial_timebase_is_refused(self):
        for clock in ({"mach_timebase_numer": 1}, {"mach_timebase_denom": 1}, {"mach_timebase_numer": 1, "mach_timebase_denom": 0},
                      {"mach_timebase_numer": 0, "mach_timebase_denom": 1}, {"mach_timebase_numer": 3, "mach_timebase_denom": 2, "x": 1}):
            build(self.dir, heard=0)
            data = json.loads((self.dir / "lane-evidence.json").read_text())
            data["clock"] = clock
            write(self.dir, data)
            with self.subTest(clock=clock):
                if "x" in clock:
                    with self.assertRaises(tool.EvidenceError):  # a full timebase with no tick readings is also inconsistent
                        tool.check_manifest(self.dir, expected_heard_lane=0)
                else:
                    with self.assertRaisesRegex(tool.EvidenceError, "Mach readings require a positive timebase"):
                        tool.check_manifest(self.dir, expected_heard_lane=0)

    def test_a_late_not_found_after_inspection_is_reported_as_missing(self):
        canary = "/CANARY-PATH-8810/lane-evidence.json"
        build(self.dir)
        with mock.patch.object(tool.os, "open", side_effect=FileNotFoundError(2, "No such file or directory", canary)):
            with self.assertRaises(tool.EvidenceError) as raised:
                tool.check_manifest(self.dir)
        self.assertEqual(str(raised.exception), "lane evidence is missing")

    def test_the_command_line_exits_0_only_for_the_matching_heard_lane(self):
        import contextlib
        import io

        def run(*args):
            out, err = io.StringIO(), io.StringIO()
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                return tool.main(list(args)), out.getvalue(), err.getvalue()

        for heard in range(4):
            build(self.dir, heard=heard)
            with self.subTest(heard=heard):
                self.assertEqual(run(str(self.dir), str(heard)), (0, "consistent (raw file agreement only)\n", ""))
                for other in range(4):
                    if other != heard:
                        self.assertEqual(run(str(self.dir), str(other)),
                                         (2, "", "inconsistent: heard_lane_index is not the requested lane\n"))
        for argument in ("4", "-1", "01", "", " 1", "1 ", "x", "\u0663", "1e0"):
            with self.subTest(argument=argument):
                self.assertEqual(run(str(self.dir), argument),
                                 (2, "", "inconsistent: the requested heard lane must be 0, 1, 2 or 3\n"))

    def test_a_huge_lane_argument_is_a_fixed_message_never_a_traceback(self):
        import contextlib
        import io
        build(self.dir)
        for digits in (4301, 10000, 100000):
            buffer = io.StringIO()
            with contextlib.redirect_stderr(buffer):
                code = tool.main([str(self.dir), "9" * digits])
            with self.subTest(digits=digits):
                self.assertEqual(code, 2)
                self.assertEqual(buffer.getvalue(), "inconsistent: the requested heard lane must be 0, 1, 2 or 3\n")

    def test_a_mach_lane_must_have_a_positive_duration(self):
        self.mach_capture()
        data = json.loads((self.dir / "lane-evidence.json").read_text())
        path = self.dir / data["lanes"][2]["callbacks_file"]
        rows = [json.loads(line) for line in path.read_text().splitlines()]
        rows[5]["end_mach_ticks"] = rows[5]["start_mach_ticks"]
        rows[5]["end_mach_ns"] = rows[5]["start_mach_ns"]
        content = "".join(json.dumps(row) + "\n" for row in rows)
        path.write_text(content)
        data["lanes"][2]["callbacks_sha256"] = sha(content.encode())
        write(self.dir, data)
        with self.assertRaisesRegex(tool.EvidenceError, "Mach lane intervals must be ordered"):
            tool.check_manifest(self.dir, expected_heard_lane=0)

    def test_missing_inputs_are_reported_by_role_and_never_by_path(self):
        import contextlib
        import io
        canary = "CANARY-PATH-7f3a"
        root = self.dir.parent / (self.dir.name + "-" + canary)
        self.addCleanup(lambda: shutil.rmtree(root, ignore_errors=True))

        def stderr_of(*args):
            buffer = io.StringIO()
            with contextlib.redirect_stderr(buffer):
                code = tool.main(list(args))
            return code, buffer.getvalue()

        code, text = stderr_of(str(root))  # a directory that does not exist
        self.assertEqual((code, text), (2, "inconsistent: lane evidence is missing\n"))
        root.mkdir()
        code, text = stderr_of(str(root))  # an existing directory with no manifest
        self.assertEqual((code, text), (2, "inconsistent: lane evidence is missing\n"))
        build(root)
        (root / "lane-0-input.f32le").unlink()
        code, text = stderr_of(str(root))
        self.assertEqual(code, 2)
        self.assertNotIn(canary, text)
        self.assertIn("evidence file is missing", text)
        with self.assertRaises(tool.EvidenceError) as raised:
            tool.check_manifest(root)
        self.assertNotIn(canary, str(raised.exception))
        # A missing fixture file is named by role too, and nothing unexpected leaks through the catch-all.
        build(self.dir)
        with self.assertRaises(tool.EvidenceError) as raised:
            tool.check_manifest(self.dir, fixture_path=root / "absent.wav")
        self.assertNotIn(canary, str(raised.exception))
        self.assertEqual(str(raised.exception), "the fixture is missing or cannot be opened")
        with mock.patch.object(tool, "check_manifest", side_effect=OSError(2, "No such file", f"/x/{canary}")):
            code, text = stderr_of(str(root))
        self.assertEqual((code, text), (2, "inconsistent: an input could not be read or is malformed\n"))
        with mock.patch.object(tool, "check_manifest", side_effect=KeyError(canary)):
            code, text = stderr_of(str(root))
        self.assertNotIn(canary, text)

    def test_complete_derived_timing_matches_raw_readings(self):
        for index in range(4):
            for field in ("since_cycle_entry_ns", "start_mach_ns", "end_mach_ns"):
                for mach in (False, True):
                    build(self.dir)
                    data = json.loads((self.dir / "lane-evidence.json").read_text())
                    if mach:
                        data["clock"] = {"mach_timebase_numer": 3, "mach_timebase_denom": 2}
                    for owner, target, key in [(4, data, "callback_entry")] + [(i, lane, "callbacks") for i, lane in enumerate(data["lanes"])]:
                        path = self.dir / target[key + "_file"]
                        rows = [json.loads(line) for line in path.read_text().splitlines()]
                        for row in rows:
                            if mach and owner == 4:
                                row["observed_entry_mach_ticks"] = row["cycle_ns"]
                                row["outer_exit_mach_ticks"] = row["outer_exit_steady_ns"]
                            elif mach:
                                row["start_mach_ticks"] = row["start_ns"]
                                row["end_mach_ticks"] = row["end_ns"]
                                row["start_mach_ns"] = row["start_ns"] * 3 // 2
                                row["end_mach_ns"] = row["end_ns"] * 3 // 2
                        if owner == index:
                            rows[1][field] = 999
                        content = "".join(json.dumps(row) + "\n" for row in rows)
                        path.write_text(content)
                        target[key + "_sha256"] = sha(content.encode())
                    write(self.dir, data)
                    with self.subTest(lane=index, field=field, mach=mach), self.assertRaises(tool.EvidenceError):
                        tool.check_manifest(self.dir)

    def test_complete_requires_a_single_rig_in_every_lane(self):
        for index in range(4):
            for value in (False, None, 1, "true"):
                data = json.loads(json.dumps(self.manifest))
                data["lanes"][index]["single_rig"] = value
                write(self.dir, data)
                with self.subTest(lane=index, value=value), self.assertRaises(tool.EvidenceError):
                    tool.check_manifest(self.dir)
        data = json.loads(json.dumps(self.manifest))
        data["complete"] = False
        data["incomplete_reasons"] = ["lane 0 changed rig"]
        data["lanes"][0]["single_rig"] = False
        write(self.dir, data)
        tool.check_manifest(self.dir)

    def test_completion_declarations_cannot_contradict_each_other(self):
        for field in ("recorder_valid", "windows_aligned"):
            for value in (False, None, 1, "true"):
                data = dict(self.manifest, **{field: value})
                write(self.dir, data)
                with self.subTest(field=field, value=value), self.assertRaises(tool.EvidenceError):
                    tool.check_manifest(self.dir)
        for value in (["incomplete"], None, "incomplete", [1]):
            write(self.dir, dict(self.manifest, incomplete_reasons=value))
            with self.subTest(reasons=value), self.assertRaises(tool.EvidenceError):
                tool.check_manifest(self.dir)
        write(self.dir, dict(self.manifest, complete=False, recorder_valid=False,
                             windows_aligned=False, incomplete_reasons=["incomplete"]))
        tool.check_manifest(self.dir)

    def test_process_identity_is_positive_and_shared_by_all_lanes(self):
        for which in range(5):
            for value in (None, True, 1.0, 0, -1, 2):
                data = json.loads(json.dumps(self.manifest))
                owner = data if which == 4 else data["lanes"][which]
                owner["process_id"] = value
                if value is None:
                    del owner["process_id"]
                write(self.dir, data)
                with self.subTest(owner=which, value=value), self.assertRaises(tool.EvidenceError):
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
                lane[f"{direction}_f32le_frames"] = len(pcm) // 8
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
        with self.assertRaisesRegex(tool.EvidenceError, "not the requested lane"):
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
        real = tool.read_exact_bounded
        reads = []

        def swapped(fd, limit, role):
            data = real(fd, limit, role)
            if data == bad:
                reads.append(1)
                entry.write_bytes(good)  # what a second read would see
            return data

        with mock.patch.object(tool, "read_exact_bounded", swapped):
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

        good = [json.loads(line) for line in (self.dir / "callback-entry.jsonl").read_text().splitlines()]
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
