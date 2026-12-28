#!/usr/bin/env python3
"""Offline synthetic renderer evidence. No renderer or host execution."""

from __future__ import annotations

import contextlib
import hashlib
import io
import itertools
import json
import os
import re
import runpy
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from a2_nam_identity import MAX_NAM_BYTES
from test_a2_nam_identity import make_child

M = runpy.run_path(str(Path(__file__).with_name("validate-a2-admission.py")))
validate = M["validate"]


def digest(data):
    return hashlib.sha256(data).hexdigest()


def payload_sha(data):
    # Renderer WAVs already contain canonical little-endian interleaved Float32.
    return digest(data[44:])


def wav(rate, frames, events):
    data = bytearray(frames * 8)
    for frame, left, right in events:
        struct.pack_into("<ff", data, frame * 8, left, right)
    return struct.pack("<4sI8sIHHIIHH4sI", b"RIFF", len(data) + 36, b"WAVEfmt ",
                       16, 3, 2, rate, rate * 8, 8, 32, b"data", len(data)) + data


def fixture_lane_wav(base, lane, instances):
    # Independent of the validator. Rows are the four renderer gains times
    # the Walsh signs' 9/8 or 7/8 modulation, in units of 1/64.
    if lane == 0:
        return base
    assert instances == 4
    scales = ((63, 49, 63, 49), (54, 54, 42, 42), (45, 35, 35, 45))[lane - 1]
    data = bytearray(base)
    for frame in range((len(data) - 44) // 8):
        scale = scales[frame % 4] / 64
        for channel in range(2):
            offset = 44 + (frame * 2 + channel) * 4
            value = struct.unpack_from("<f", data, offset)[0]
            struct.pack_into("<f", data, offset, value * scale)
    return bytes(data)


def change(path, before, after):
    text = path.read_text()
    assert before in text, before
    path.write_text(text.replace(before, after, 1))


def refresh_output_event(capture, index, *, gpu=False, cpu=False, control=False):
    """Keep synthetic event identities aligned after an intentional buffer edit."""
    if gpu:
        path, marker = capture.paths["log"], f"a2_admission index={index} "
        output_sha = payload_sha(capture.gpu[index].read_bytes())
    elif cpu:
        path, marker = capture.paths["cpu_log"], f"a2_control index={index} "
        output_sha = payload_sha(capture.cpu[index].read_bytes())
    else:
        path, marker = capture.control_logs[index], "a2_control index=0 "
        output_sha = payload_sha(capture.controls[index].read_bytes())
    lines = path.read_text().splitlines()
    for line_index, line in enumerate(lines):
        if line.startswith(marker):
            lines[line_index] = re.sub(r"output_sha256=[0-9a-f]{64}",
                                       f"output_sha256={output_sha}", line, count=1)
            break
    else:
        raise AssertionError(marker)
    path.write_text("\n".join(lines) + "\n")


def refresh_timing_trace(capture, path=None, role="admission"):
    path = path or capture.paths["log"]
    lines = path.read_text().splitlines()
    marker = f"a2_timing_trace role={role} "
    for index, line in enumerate(lines):
        if line.startswith(marker):
            lines[index] = re.sub(r"timing_sha256=[0-9a-f]{64}",
                                  f"timing_sha256={digest(capture.paths['timing'].read_bytes())}", line)
            lines[index] = re.sub(r"deadline_sha256=[0-9a-f]{64}",
                                  f"deadline_sha256={digest(capture.paths['deadline'].read_bytes())}", lines[index])
            break
    else:
        raise AssertionError(marker)
    path.write_text("\n".join(lines) + "\n")


class Capture:
    """Construct pinned bytes. Only tests of downstream gates explicitly re-pin mutations."""

    def __init__(self, root, *, instances=1, tier="Lite", block=128, rate=48000,
                 frames=1920, quanta=15, delayed=True, stages=1, child=None, excitation=None):
        if child is None:
            child = 0 if tier == "Lite" else 1
        # Host delay is rounded once after summing the serial stages.
        added = {44100: (706, 1411, 2117, 2822)[stages - 1],
                 48000: 768 * stages, 96000: 1536 * stages}[rate]
        baseline = {44100: 29, 48000: 0, 96000: 76}[rate]
        total = baseline + added
        reference = 768 * stages if delayed else 0
        due = (quanta - 5) * stages
        record_id = f"Mac16,1-25A123b-{tier.lower()}.json"
        self.paths = {key: root / key for key in ("model", "renderer", "serialized_model",
                                                    "log", "cpu_log", "timing", "deadline")}
        self.paths.update(record=root / record_id, input=root / "stimulus.wav")
        # Match the production container selection fields. Source and loaded
        # model bytes are intentionally identical because Processor stores the
        # exact file bytes in its ModelAsset.
        model = dict(architecture="SlimmableContainer", version="0.7.0", sample_rate=48000,
                     weights=[], config=dict(submodels=[
                         dict(max_value=0.33, model=make_child(3)),
                         dict(max_value=0.66, model=make_child(8)),
                         dict(max_value=1.0, model=make_child(3))]))
        model_bytes = json.dumps(model, separators=(",", ":")).encode("utf-8")
        self.paths["model"].write_bytes(model_bytes)
        self.paths["serialized_model"].write_bytes(model_bytes)
        self.paths["renderer"].write_bytes(b"fixture renderer")
        record = dict(
            schema="pulp.gpu-a2-calibration", schema_version=1, synthetic=False,
            measured_at="2026-12-27T00:00:00Z",
            sdk=dict(revision="1" * 40, modified=False, dawn_revision="2" * 40,
                     a2_program_sha256="3" * 64),
            machine=dict(hardware_model="Mac16,1", macos_build="25A123b"),
            gpu=dict(name="Fixture GPU", vendor_id=1, device_id=1, native_device_id=1,
                     native_authenticated=True, registry_id="fixture-registry"),
            model=dict(kind=tier.lower(), sample_rate=48000, block_size=128, slots=3),
            cells=[])
        # The official calibrator records one stream at 128 frames plus
        # four streams at each block size. Count only callbacks that submit
        # measured quanta after the 375-quantum warmup.
        for hz in (44100, 48000, 96000):
            for frames_per_block, streams in ((128, 1), (32, 4), (64, 4), (128, 4)):
                quanta_count = 112500 * streams
                callbacks = 103359 if (hz, frames_per_block) == (44100, 128) else 112500
                record["cells"].append(dict(host_sample_rate=hz, host_block_size=frames_per_block,
                                            instances=streams, paced_callbacks=callbacks,
                                            delivery_us=[[100, quanta_count]],
                                            summary=dict(quanta=quanta_count, worst_us=100, p95_us=100, p99_us=100),
                                            missed=0, late=0, invalid=0, passed=True))
        self.paths["record"].write_text(json.dumps(record, separators=(",", ":")) + "\n")
        self.manifest = root / "manifest.json"
        self.approved = dict(rate=rate, block=block, frames=frames, instances=instances, tier=tier,
                             selected_child_index=child,
                             gpu_stages=stages, cpu_reference_chain_delay=reference, hw_model="Mac16,1",
                             os_build="25A123b", sha256={}, rows=[])
        self.cpu, self.gpu, self.controls, self.control_logs = [], [], [], []
        self.args = dict(log=self.paths["log"], cpu_log=self.paths["cpu_log"], input_wav=self.paths["input"],
                         model=self.paths["model"], serialized_model=self.paths["serialized_model"],
                         renderer=self.paths["renderer"], manifest=self.manifest, timing=self.paths["timing"],
                         deadline=self.paths["deadline"], cpu_outputs=self.cpu, gpu_outputs=self.gpu,
                         cpu_controls=self.controls, rate=rate, block=block, instances=instances, tier=tier,
                         cpu_control_logs=self.control_logs, expected_child_index=child,
                         latency=total, expected_blocks=due, expected_stages=stages)
        durations, deadlines = [], []
        for frame in range(0, frames, block):
            end = min(frame + block, frames)
            budget = int(end / rate * 1e9) - int(frame / rate * 1e9)
            elapsed = 52000 + frame // block
            start = 100 if frame == block else 30
            durations.append(str(elapsed))
            deadlines.append(f"{elapsed} {start} {budget} {budget - start - elapsed}")
        self.paths["timing"].write_text("\n".join(durations) + "\n")
        self.paths["deadline"].write_text("\n".join(deadlines) + "\n")
        gpu_trace = (f"a2_timing_trace role=admission callback_count={len(durations)} "
                     f"timing_sha256={digest(self.paths['timing'].read_bytes())} "
                     f"deadline_sha256={digest(self.paths['deadline'].read_bytes())}")
        lite, full = (stages, 0) if tier == "Lite" else (0, stages)

        def status(active):
            return (f"a2_lite_stages={lite} a2_full_stages={full} "
                    f"active_a2_gpu_stages={active} a2_refusal=none")

        log = [
            f"a2_renderer_header role=admission host_rate={rate} host_block_frames={block} instance_count={instances}",
            "scheduled_deadline_misses=0 max_callback_start_delay_ns=100 max_completion_lateness_ns=0",
            "callback_overruns=0",
            f"host_rate={rate} total_latency_samples={total} gpu_stages={stages} reference_chain_delay=0 "
            + status(stages),
            f"gpu_blocks={due} fallback_blocks=0 completed_blocks={due + 1} recovery_reason=0 "
            f"added_latency_samples={added}",
        ]
        cpu_log = [f"a2_renderer_header role=reference host_rate={rate} host_block_frames={block} instance_count={instances}",
                   "callback_overruns=0",
                   f"host_rate={rate} total_latency_samples={baseline} gpu_stages=0 "
                   f"reference_chain_delay={reference} " + status(0)]
        isolated = [f"a2_renderer_header role=isolated host_rate={rate} host_block_frames={block} instance_count=1",
                    "callback_overruns=0",
                    f"host_rate={rate} total_latency_samples={baseline} gpu_stages=0 "
                    f"reference_chain_delay={reference} " + status(0)]
        base_events = excitation if excitation is not None else [
            (12, .25, .125), (13, .125, -.0625), (14, -.2, .1), (15, .3, -.15)]
        base_stimulus = wav(rate, frames, base_events)
        self.paths["input"].write_bytes(base_stimulus)
        for i in range(instances):
            gain = (8 - i) / 8
            stimulus = fixture_lane_wav(base_stimulus, i, instances)
            for files, name, delay in ((self.cpu, "cpu", total if delayed else 0),
                                       (self.controls, "control", total if delayed else 0),
                                       (self.gpu, "gpu", total)):
                output = root / f"{name}-{i}.wav"
                events = [(delay + frame,
                           struct.unpack_from("<ff", stimulus, 44 + frame * 8)[0] * 2,
                           -struct.unpack_from("<ff", stimulus, 44 + frame * 8)[1] * 2)
                          for frame, _, _ in base_events]
                if excitation is None:
                    events.append((frames - 1 - total + delay, gain / 8192, -gain / 4096))
                output.write_bytes(wav(rate, frames, events))
                files.append(output)
            record_sha = digest(self.paths["record"].read_bytes())
            model_sha = digest(self.paths["serialized_model"].read_bytes())
            input_sha = payload_sha(stimulus)
            cpu_output_sha = payload_sha(self.cpu[-1].read_bytes())
            control_output_sha = payload_sha(self.controls[-1].read_bytes())
            gpu_output_sha = payload_sha(self.gpu[-1].read_bytes())
            self.approved["rows"].append(dict(index=i, record_filename=record_id, record_sha256=record_sha,
                                              serialized_model_sha256=model_sha, tier=tier, provider_admitted=True,
                                              selected_child_index=child,
                                              control_input_sha256=input_sha,
                                              control_output_sha256=control_output_sha))
            selection = f"serialized_model_sha256={model_sha} tier={tier} selected_child_index={child}"
            log.append(f"a2_admission index={i} input_sha256={input_sha} output_sha256={gpu_output_sha} "
                       f"record_filename={record_id} record_sha256={record_sha} "
                       f"{selection} provider_admitted=1")
            cpu_log.append(f"a2_control index={i} role=reference input_sha256={input_sha} "
                           f"output_sha256={cpu_output_sha} {selection}")
            control_log = root / f"control-{i}.log"
            control_log.write_text("\n".join(isolated + [f"a2_control index=0 role=isolated input_sha256={input_sha} "
                                                           f"output_sha256={control_output_sha} {selection}"]) + "\n")
            self.control_logs.append(control_log)
        if instances == 4:
            for lines, active, blocks in ((log, stages, due), (cpu_log, 0, 0)):
                for i in range(4):
                    completed = blocks + 1 if active else 0
                    lines.append(f"instance_gpu index={i} stages={active} blocks={blocks} fallback=0 "
                                 f"completed_blocks={completed} "
                                 + status(active))
                lines.append(f"instances=4 gpu_instances={4 if active else 0} total_gpu_blocks={4 * blocks} "
                             "total_fallback_blocks=0 callback_overruns=0")
        log.insert(1, gpu_trace)
        self.paths["log"].write_text("\n".join(log) + "\n")
        self.paths["cpu_log"].write_text("\n".join(cpu_log) + "\n")
        self.pin_files()
        self.args["expected_record_sha256"] = self.approved["sha256"]["record"]

    def pin_files(self):
        self.approved["sha256"] = {key: digest(path.read_bytes()) for key, path in self.paths.items()}
        for i, row in enumerate(self.approved["rows"]):
            row["control_log_sha256"] = digest(self.control_logs[i].read_bytes())
            for key, files in (("cpu", self.cpu), ("gpu", self.gpu), ("control", self.controls)):
                row[key + "_sha256"] = digest(files[i].read_bytes())
            row["control_output_sha256"] = payload_sha(self.controls[i].read_bytes())
        self.pin_manifest()

    def pin_manifest(self, text=None):
        self.manifest.write_text(json.dumps(self.approved) if text is None else text)
        self.args["manifest_sha256"] = digest(self.manifest.read_bytes())

    def check(self, **changes):
        return validate(**(self.args | changes))

    def cli_args(self, report):
        names = dict(latency="latency-samples", alignment="alignment-frames", expected_blocks="gpu-blocks-per-instance",
                     expected_stages="gpu-stages", cpu_outputs="cpu-output", gpu_outputs="gpu-output",
                     cpu_controls="cpu-control", cpu_control_logs="cpu-control-log")
        argv = ["validate-a2-admission.py", "--report", str(report)]
        for key, value in self.args.items():
            argv.append("--" + names.get(key, key.replace("_", "-")))
            argv.extend(map(str, value if isinstance(value, list) else [value]))
        return argv


class ActiveA2AdmissionTests(unittest.TestCase):
    def fixture(self, **kwargs):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        return Capture(Path(tmp.name), **kwargs)

    @staticmethod
    def delayed_payload(data, delay, rate):
        frames = (len(data) - 44) // 8
        result = bytearray(wav(rate, frames, []))
        if delay < frames:
            result[44 + delay * 8:] = data[44:44 + (frames - delay) * 8]
        return bytes(result)

    def test_lite_one_instance_measured_timing_and_exact_json(self):
        capture = self.fixture()
        report = capture.check()
        self.assertTrue(report["claims"]["active_a2_delivery"])
        self.assertFalse(report["claims"]["a2_realtime_support"])
        self.assertEqual(report["timing"]["callback_count"], 15)
        self.assertEqual(report["timing"]["max_callback_start_delay_ns"], 100)
        self.assertEqual(report["timing"]["minimum_callback_slack_ns"], 2666667 - 100 - 52001)
        self.assertEqual(report["fixture"]["gpu_blocks_per_instance"], 10)
        self.assertEqual(report["fixture"]["latency_samples"], 768)
        self.assertTrue(report["audio"][0]["exact_match"])
        self.assertIsNone(report["audio"][0]["peak_residual_dbfs"])
        self.assertEqual(report["audio"][0]["channel_peak_residual_dbfs"], [None, None])
        self.assertEqual(report, json.loads(json.dumps(report, allow_nan=False)))
        for key in ("renderer", "model", "serialized_model", "timing", "deadline", "input", "log", "cpu_log"):
            self.assertEqual(report["provenance"][key]["sha256"], capture.approved["sha256"][key])

    def test_cross_block_evidence_is_rejected_by_renderer_header(self):
        with tempfile.TemporaryDirectory() as wide_root, tempfile.TemporaryDirectory() as narrow_root:
            wide = Capture(Path(wide_root), instances=4, block=128)
            narrow = Capture(Path(narrow_root), instances=4, block=32)
            args = dict(narrow.args)
            args["log"], args["cpu_log"] = wide.args["log"], wide.args["cpu_log"]
            for key in ("cpu_outputs", "gpu_outputs", "cpu_controls", "cpu_control_logs"):
                args[key] = wide.args[key]
            with self.assertRaisesRegex(ValueError, "log hash mismatch|renderer header"):
                validate(**args)

    def test_renderer_header_and_trace_bind_declared_cell_and_sidecars(self):
        c = self.fixture(instances=4, block=32)
        original = c.paths["log"].read_text()
        c.paths["log"].write_text(original.replace("host_block_frames=32", "host_block_frames=128", 1))
        c.pin_files()
        with self.assertRaisesRegex(ValueError, "renderer header"):
            c.check()
        c.paths["log"].write_text(original)
        change(c.paths["timing"], "52000\n", "52001\n")
        change(c.paths["deadline"], "52000 30 666666 614636", "52001 30 666666 614635")
        c.pin_files()
        with self.assertRaisesRegex(ValueError, "trace digests"):
            c.check()

    def test_full_four_independent_lanes(self):
        report = self.fixture(instances=4, tier="Full", block=32).check()
        self.assertEqual([row["gain"] for row in report["audio"]], [1, .875, .75, .625])
        self.assertEqual(report["delivery"]["aggregate"]["gpu_instances"], 4)
        self.assertEqual(report["delivery"]["aggregate"]["gpu"], 40)
        self.assertEqual(len(report["delivery"]["admission"]), 4)
        self.assertEqual(len(report["cpu_reference"]["instances"]), 4)
        self.assertEqual(report["timing"]["callback_count"], 60)
        for i in range(4):
            for key in ("cpu", "gpu", "control", "control_log"):
                self.assertIn(f"{key}_{i}", report["provenance"])

    def test_delayed_bypass_is_rejected_at_every_qualified_rate(self):
        for rate, instances in itertools.product((44100, 48000, 96000), (1, 4)):
            quanta = M["model_quanta"](1920, rate, 128)
            c = self.fixture(rate=rate, quanta=quanta, instances=instances)
            self.assertTrue(c.check())
            for i in range(instances):
                lane = fixture_lane_wav(c.paths["input"].read_bytes(), i, instances)
                delayed = self.delayed_payload(lane, c.args["latency"], rate)
                for files in (c.cpu, c.controls, c.gpu):
                    files[i].write_bytes(delayed)
                refresh_output_event(c, i, cpu=True)
                refresh_output_event(c, i, control=True)
                refresh_output_event(c, i, gpu=True)
            c.pin_files()
            with self.subTest(rate=rate, instances=instances), self.assertRaisesRegex(ValueError, "wet effect"):
                c.check()

    def test_delayed_bypass_with_unrelated_tail_impulse_is_rejected(self):
        for rate, instances in itertools.product((44100, 48000, 96000), (1, 4)):
            c = self.fixture(rate=rate, quanta=M["model_quanta"](1920, rate, 128), instances=instances)
            for i in range(instances):
                lane = fixture_lane_wav(c.paths["input"].read_bytes(), i, instances)
                delayed = bytearray(self.delayed_payload(lane, c.args["latency"], rate))
                self.assertEqual(struct.unpack_from("<ff", delayed, len(delayed) - 8), (0., 0.))
                struct.pack_into("<f", delayed, len(delayed) - 8, .01)
                for files in (c.cpu, c.controls, c.gpu):
                    files[i].write_bytes(delayed)
                refresh_output_event(c, i, cpu=True)
                refresh_output_event(c, i, control=True)
                refresh_output_event(c, i, gpu=True)
            c.pin_files()
            with self.subTest(rate=rate, instances=instances), self.assertRaisesRegex(ValueError, "wet effect"):
                c.check()

    def test_all_four_gpu_outputs_must_remain_independent(self):
        c = self.fixture(instances=4, excitation=[(frame, .25, .125) for frame in range(12, 16)])
        for i in range(4):
            output = bytearray(c.cpu[i].read_bytes())
            struct.pack_into("<ff", output, 44 + 780 * 8, 0.0, 0.0)
            for path in (c.cpu[i], c.controls[i], c.gpu[i]):
                path.write_bytes(output)
            refresh_output_event(c, i, cpu=True)
            refresh_output_event(c, i, control=True)
            refresh_output_event(c, i, gpu=True)
        lanes = [list(struct.iter_unpack("<ff", path.read_bytes()[44:])) for path in c.gpu[1:]]
        mix = b"".join(struct.pack("<ff",
                                    (960 * left[0] + 1120 * middle[0] + 1344 * right[0]) / 2415,
                                    (960 * left[1] + 1120 * middle[1] + 1344 * right[1]) / 2415)
                       for left, middle, right in zip(*lanes))
        self.assertEqual(mix, c.gpu[0].read_bytes()[44:])
        c.pin_files()
        with self.assertRaisesRegex(ValueError, "independent"):
            c.check()

    def test_common_converter_lead_in_precedes_lane_excitation(self):
        # At 96 kHz the first reachable return tap is frame 1542.
        # Four independent Lite controls have common model bias before
        # their modulated input can reach the output at the reported PDC.
        for block in (32, 64, 128):
            c = self.fixture(rate=96000, block=block, instances=4, frames=3840, quanta=15,
                             excitation=[(frame, .25, .125) for frame in range(192)])
            for i in range(4):
                data = bytearray(c.gpu[i].read_bytes())
                for frame in range(1555, 1585):
                    sample = .001 + i * .0000009
                    struct.pack_into("<ff", data, 44 + frame * 8, sample, sample)
                for files in (c.cpu, c.controls, c.gpu):
                    files[i].write_bytes(data)
                refresh_output_event(c, i, cpu=True)
                refresh_output_event(c, i, control=True)
                refresh_output_event(c, i, gpu=True)
            c.pin_files()
            with self.subTest(block=block):
                self.assertTrue(c.check()["audio"][0]["exact_match"])
                # Full-tail parity still covers the common lead-in.
                changed = bytearray(c.gpu[0].read_bytes())
                struct.pack_into("<ff", changed, 44 + 1562 * 8, .002, .002)
                c.gpu[0].write_bytes(changed)
                refresh_output_event(c, 0, gpu=True)
                c.pin_files()
                with self.assertRaisesRegex(ValueError, "parity"):
                    c.check()

    def test_rank_gate_covers_first_identifiable_and_post_latency_rows(self):
        # Early distinguishable but collinear lanes must not be excused
        # just because the conversion group delay has not yet elapsed.
        for begin, step in ((1555, .0001), (1612, .0000009)):
            c = self.fixture(rate=96000, instances=4, frames=3840, quanta=15,
                             excitation=[(frame, .25, .125) for frame in range(192)])
            for i in range(4):
                data = bytearray(c.gpu[i].read_bytes())
                for frame in range(begin, begin + 32):
                    sample = .001 + i * step
                    struct.pack_into("<ff", data, 44 + frame * 8, sample, sample)
                for files in (c.cpu, c.controls, c.gpu):
                    files[i].write_bytes(data)
                refresh_output_event(c, i, cpu=True)
                refresh_output_event(c, i, control=True)
                refresh_output_event(c, i, gpu=True)
            c.pin_files()
            with self.subTest(begin=begin), self.assertRaisesRegex(ValueError, "independent"):
                c.check()

    @staticmethod
    def copy_output_span(c, start, end, source=0, targets=(1, 2, 3)):
        delay = c.args["latency"]
        begin, stop = 44 + (delay + start) * 8, 44 + (delay + end) * 8
        for i in targets:
            for files in (c.cpu, c.controls, c.gpu):
                output = bytearray(files[i].read_bytes())
                output[begin:stop] = files[source].read_bytes()[begin:stop]
                files[i].write_bytes(output)
            refresh_output_event(c, i, cpu=True)
            refresh_output_event(c, i, control=True)
            refresh_output_event(c, i, gpu=True)
        c.pin_files()

    def test_pair_duplication_shorter_than_a_rank_window(self):
        c = self.fixture(instances=4, frames=1920, quanta=15,
                         excitation=[(frame, .25, .125) for frame in range(256)])
        self.copy_output_span(c, 109, 110, source=1, targets=(2,))
        c.check()
        self.copy_output_span(c, 109, 113, source=1, targets=(2,))
        with self.assertRaisesRegex(ValueError, "copied output lanes"):
            c.check()

    def test_quiet_pair_copies_across_a_walsh_cycle(self):
        # Lanes 0 and 1 separate only on odd phases. The intervening
        # 1/64 gain differences do not erase a continuous stereo copy.
        events = [(f, -1/1024, -1/1024) for f in range(256)]
        for source, target in itertools.combinations(range(4), 2):
            with self.subTest(pair=(source, target)):
                c = self.fixture(instances=4, excitation=events)
                self.copy_output_span(c, 109, 112, source, (target,))
                c.check()
                self.copy_output_span(c, 112, 113, source, (target,))
                with self.assertRaisesRegex(ValueError, "copied output lanes"):
                    c.check()

    def test_converted_pair_resolution_uses_source_phase_and_total_latency(self):
        # For 0 vs 1 the gain gap alternates 1/64 and 15/64. At these
        # levels, only an odd phase at 1/1024 resolves that pair, even
        # though 0 vs 3 is resolvable throughout. 735 shifts the phase.
        for rate, frames, quanta in ((44100, 5056, 43), (96000, 3840, 15)):
            with self.subTest(rate=rate):
                events = [(f, .25, .125) for f in range(192)]
                for f in range(96, 104):
                    level = 1/1024 if f % 2 == 0 else 1/16384
                    events[f] = (f, level, level)
                c = self.fixture(rate=rate, block=64, frames=frames, quanta=quanta,
                                 instances=4, excitation=events)
                self.copy_output_span(c, 96, 104, targets=(1,))
                c.check()
                self.copy_output_span(c, 96, 104, targets=(3,))
                with self.assertRaisesRegex(ValueError, "copied output lanes"):
                    c.check()

    def test_common_responses_without_resolvable_drive_or_output(self):
        check = M["require_distinct_excited_frames"]
        bias = [.001, .001] * 8
        for stereo in ((0., 0.), (.25, -.25), (1/32768, 1/32768)):
            with self.subTest(stereo=stereo):
                check([bias] * 4, list(stereo) * 8, 0)
        # The same converter lead-in, then silence or a sub-floor response
        # despite resolvable input. Neither is a copied signal.
        dry = [1/1024] * 32
        check([bias + [0., 0., 1e-7, -1e-7] * 4] * 4, dry, 8)
        # A shared left channel alone is not an exact stereo copy.
        check([[.001, .001 + i * 1e-8] * 16 for i in range(4)], dry, 0)

    def test_pair_copy_needs_more_than_an_isolated_crossing(self):
        check = M["require_distinct_excited_frames"]
        # The inputs to lanes 0 and 1 are distinguishable only once.
        lanes = [[.001 * i] * 16 for i in (1, 1, 2, 3)]
        check(lanes, [1/1024] * 4 + [1/16384] * 12, 0)
        # Two short coincidences separated by a silent frame.
        check(lanes, [1/1024] * 6 + [0.] * 2 + [1/1024] * 6 + [0.] * 2, 0)

    def test_quiet_phase_does_not_break_a_continuous_pair_copy(self):
        # At 1/32768 the source and wet signal are above the floor but
        # no pair resolves the input difference on that phase.
        events = [(f, .25, .125) for f in range(128)]
        for f in range(104, 112):
            level = 1/1024 if f % 2 else 1/32768
            events[f] = (f, level, level)
        c = self.fixture(instances=4, excitation=events)
        c.check()
        self.copy_output_span(c, 104, 112, targets=(1,))
        with self.assertRaisesRegex(ValueError, "copied output lanes"):
            c.check()

    def test_lane_collapse_after_a_long_independent_prefix(self):
        # Cover a collapse wholly inside the capture, one after a long
        # independent prefix and a final half-window of stereo samples.
        for start, end in ((2304, 2816), (4096, 4608), (4576, 4608), (4533, 4565),
                           (4533, 4547), (4576, 4587), (1103, 1107), (2237, 2238)):
            with self.subTest(start=start):
                c = self.fixture(instances=4, frames=5376, quanta=42,
                                 excitation=[(frame, .25, .125) for frame in range(4608)])
                c.check()
                self.copy_output_span(c, start, end)
                with self.assertRaisesRegex(ValueError, "independent"):
                    c.check()

    def test_quiet_lane_collapse_after_a_long_independent_prefix(self):
        for start, end in ((4533, 4547), (4576, 4587)):
            with self.subTest(start=start, end=end):
                events = [(frame, 1/1024, 1/1024) if start <= frame < end else (frame, .25, .125)
                          for frame in range(4608)]
                c = self.fixture(instances=4, frames=5376, quanta=42, excitation=events)
                c.check()
                # Even the closest pair is distinct in the original wet output.
                lanes = [struct.iter_unpack("<ff", path.read_bytes()[44:]) for path in c.gpu]
                delay = c.args["latency"]
                span = itertools.islice(zip(*lanes), delay + start, delay + end)
                gap = min(abs(a - b) for row in span for channel in zip(*row)
                          for a, b in itertools.combinations(channel, 2))
                self.assertEqual(gap, 1/32768)
                self.assertGreater(gap, M["PARITY_LIMIT"])
                self.copy_output_span(c, start, end)
                with self.assertRaisesRegex(ValueError, "identical excited frame in all four output lanes"):
                    c.check()

    def test_audio_must_have_resolvable_energy_and_input_correspondence(self):
        c = self.fixture()
        for path in (c.cpu[0], c.controls[0]):
            path.write_bytes(wav(48000, 1920, [(780, 1e-5, 1e-5)]))
        c.gpu[0].write_bytes(wav(48000, 1920, [(1156, 1e-12, 1e-12)]))
        refresh_output_event(c, 0, cpu=True)
        refresh_output_event(c, 0, control=True)
        refresh_output_event(c, 0, gpu=True)
        c.pin_files()
        with self.assertRaisesRegex(ValueError, "resolvable|correspondence"):
            c.check()

    def test_three_walsh_phases_reproduce_lane_zero_exactly(self):
        events = [(frame, .25, .125) for frame in (13, 14, 15)]
        for tier in ("Lite", "Full"):
            c = self.fixture(instances=4, tier=tier, excitation=events)
            # The weighted mix has exactly the approved lane-zero payload,
            # including its signed zeros. No stale pin or parity error can help.
            lanes = [struct.iter_unpack("<f", path.read_bytes()[44:]) for path in c.gpu[1:]]
            mix = b"".join(struct.pack("<f", (960 * a + 1120 * b + 1344 * d) / 2415)
                           for (a,), (b,), (d,) in zip(*lanes))
            self.assertEqual(mix, c.gpu[0].read_bytes()[44:])
            self.assertIn("output_sha256=" + digest(mix), c.paths["log"].read_text())
            with self.subTest(tier=tier), self.assertRaisesRegex(ValueError, "rank"):
                c.check()

    def test_each_walsh_phase_needs_resolvable_excitation_after_mono_fold(self):
        # Even a loud stereo pair can cancel at Processor::gateInput.
        for phase in range(4):
            for weak in ((0., 0.), (1e-9, 1e-9), (.25, -.25)):
                events = [(12 + i, *(weak if i == phase else (.25, .125))) for i in range(4)]
                c = self.fixture(instances=4, excitation=events)
                with self.subTest(phase=phase, weak=weak), self.assertRaisesRegex(ValueError, "rank"):
                    c.check()
        # A single lane doesn't require modulation. Four lanes may excite
        # their phases in different cycles, on either input channel.
        self.fixture(excitation=[(13, .25, .125)]).check()
        self.fixture(instances=4, excitation=[(12, .25, 0), (21, 0, .125),
                                             (34, -.125, 0), (79, 0, -.25)]).check()

    def test_same_kind_sibling_rejected_in_any_renderer_role(self):
        c = self.fixture(instances=4, child=2)
        report = c.check()
        self.assertEqual(report["fixture"]["selected_child_index"], 2)
        for rows in (report["delivery"]["admission"], report["cpu_reference"]["control"],
                     [lane["control_selection"] for lane in report["audio"]]):
            self.assertEqual([row["selected_child_index"] for row in rows], [2] * 4)
        for path, reason in ((c.paths["log"], "admission rows"), (c.paths["cpu_log"], "control selection"),
                             (c.control_logs[3], "control selection")):
            with self.subTest(role=path.name):
                original = path.read_text()
                # Only the final lane changes. Re-pin the log, keeping the
                # artifact, Lite kind, record and all audio bytes identical.
                before, field, after = original.rpartition("selected_child_index=2")
                self.assertTrue(field)
                path.write_text(before + "selected_child_index=0" + after)
                c.pin_files()
                with self.assertRaisesRegex(ValueError, reason):
                    c.check()
                path.write_text(original)

    def test_expected_child_is_independent_of_all_capture_pins(self):
        c = self.fixture(child=2)
        with self.assertRaisesRegex(ValueError, "manifest disagrees with selected_child_index"):
            c.check(expected_child_index=0)
        for value in (None, False, -1, 2.0, "2"):
            with self.subTest(value=value), self.assertRaisesRegex(ValueError, "expected child index"):
                c.check(expected_child_index=value)
        c.approved["selected_child_index"] = 0
        c.pin_manifest()
        with self.assertRaisesRegex(ValueError, "admission identity"):
            c.check(expected_child_index=0)

    def test_missing_or_malformed_child_identity(self):
        c = self.fixture()
        for target in (c.approved, c.approved["rows"][0]):
            for value in (None, False, 0.0, "0", -1):
                with self.subTest(value=value):
                    target["selected_child_index"] = value
                    if value is None:
                        del target["selected_child_index"]
                    c.pin_manifest()
                    with self.assertRaises(ValueError):
                        c.check()
            target["selected_child_index"] = 0
        for path in (c.paths["log"], c.paths["cpu_log"], c.control_logs[0]):
            original = path.read_text()
            for field in ("", " selected_child_index=-1", " selected_child_index=00",
                          " selected_child_index=0 selected_child_index=2"):
                with self.subTest(role=path.name, field=field):
                    path.write_text(original.replace(" selected_child_index=0", field))
                    c.pin_files()
                    with self.assertRaisesRegex(ValueError, "unexpected renderer row"):
                        c.check()
            path.write_text(original)

    def test_isolated_control_requires_its_own_cpu_selection_and_artifact(self):
        c = self.fixture()
        with self.assertRaisesRegex(ValueError, "per lane"):
            c.check(cpu_control_logs=[])
        with self.assertRaisesRegex(ValueError, "reused"):
            c.check(cpu_control_logs=[c.paths["cpu_log"]])
        path = c.control_logs[0]
        original = path.read_text()
        model = c.approved["sha256"]["serialized_model"]
        for text in (original.replace(model, "0" * 64), original.replace("tier=Lite", "tier=Full"),
                     original.replace("index=0", "index=1"), original.replace("a2_refusal=none", "a2_refusal=no_record"),
                     "\n".join(original.splitlines()[:-1]), original + original.splitlines()[-1] + "\n",
                     c.paths["log"].read_text()):
            with self.subTest(text=text), self.assertRaises(ValueError):
                path.write_text(text)
                c.pin_files()
                c.check()

    def test_uncalibrated_diagnostic_and_cpu_control_cannot_supply_admission(self):
        c = self.fixture()
        log = c.paths["log"]
        original = log.read_text()
        admission = next(line for line in original.splitlines() if line.startswith("a2_admission "))
        for replacement in ("", "a2_diagnostic uncalibrated=1", c.paths["cpu_log"].read_text().splitlines()[-1]):
            with self.subTest(replacement=replacement), self.assertRaises(ValueError):
                log.write_text(original.replace(admission + "\n", replacement + "\n" if replacement else ""))
                c.pin_files()
                c.check()

    def test_product_requires_four_streams_and_same_rate_single_even_on_one_lane(self):
        for lanes in (1, 4):
            c = self.fixture(instances=lanes)
            for number in (4, 7):  # 48 kHz single, 48 kHz four, both at 128
                for field, value in (("passed", False), ("paced_callbacks", 10000)):
                    data = json.loads(c.paths["record"].read_bytes())
                    data["cells"][number][field] = value
                    with self.subTest(lanes=lanes, number=number, field=field), self.assertRaises(ValueError):
                        M["parse_calibration_record"](json.dumps(data).encode(), c.approved, "Lite", 48000, 128, lanes)
                data = json.loads(c.paths["record"].read_bytes())
                del data["cells"][number]
                with self.subTest(missing=number), self.assertRaises(ValueError):
                    M["parse_calibration_record"](json.dumps(data).encode(), c.approved, "Lite", 48000, 128, lanes)

    @staticmethod
    def failed_calibration_record(capture, index, *, quanta=3, callbacks=1,
                                  missed=1, late=0, invalid=0, empty=False):
        data = json.loads(capture.paths["record"].read_bytes())
        cell = data["cells"][index]
        cell.update(missed=missed, late=late, invalid=invalid, passed=False,
                    paced_callbacks=callbacks)
        if empty:
            cell.update(delivery_us=[], summary=dict(quanta=0, worst_us=0, p95_us=0, p99_us=0))
        else:
            cell.update(delivery_us=[[100, quanta]],
                        summary=dict(quanta=quanta, worst_us=100, p95_us=100, p99_us=100))
        return json.dumps(data, separators=(",", ":")).encode()

    def test_failed_four_stream_cell_is_bounded_and_disqualifies_both_counts(self):
        c = self.fixture()
        record = self.failed_calibration_record(c, 6, quanta=3, callbacks=1, missed=1)
        # The failed 48 kHz/64-frame x4 observation does not poison an
        # unrelated 128-frame shape, even when it is selected for one lane.
        for lanes in (1, 4):
            with self.subTest(lanes=lanes):
                M["parse_calibration_record"](record, c.approved, "Lite", 48000, 128, lanes)
        for lanes in (1, 4):
            with self.subTest(lanes=lanes, block=64), self.assertRaisesRegex(ValueError, "failed calibration four-stream"):
                M["parse_calibration_record"](record, c.approved, "Lite", 48000, 64, lanes)

    def test_failed_single_stream_baseline_disqualifies_the_entire_rate(self):
        c = self.fixture()
        record = self.failed_calibration_record(c, 4, empty=True, callbacks=0, missed=1)
        for block in (32, 64, 128):
            for lanes in (1, 4):
                with self.subTest(block=block, lanes=lanes), self.assertRaisesRegex(
                        ValueError, "failed calibration single-stream baseline"):
                    M["parse_calibration_record"](record, c.approved, "Lite", 48000, block, lanes)
        # The same failed baseline is host and tier specific. Other rates keep
        # their independent positive observations.
        M["parse_calibration_record"](record, c.approved, "Lite", 44100, 32, 4)

    def test_two_failed_cells_keep_unrelated_shapes_independent(self):
        c = self.fixture()
        data = json.loads(c.paths["record"].read_bytes())
        data["cells"][6] = json.loads(self.failed_calibration_record(c, 6, quanta=3, callbacks=1).decode())["cells"][6]
        data["cells"][7] = json.loads(self.failed_calibration_record(c, 7, empty=True, callbacks=0, missed=1).decode())["cells"][7]
        record = json.dumps(data, separators=(",", ":")).encode()
        M["parse_calibration_record"](record, c.approved, "Lite", 48000, 32, 4)
        for block in (64, 128):
            with self.subTest(block=block), self.assertRaises(ValueError):
                M["parse_calibration_record"](record, c.approved, "Lite", 48000, block, 4)

    def test_failed_calibration_rejects_missing_malformed_and_unbounded_observations(self):
        c = self.fixture()
        for record in (
                self.failed_calibration_record(c, 6, empty=True, callbacks=0, missed=1).replace(
                    b'"summary":{"quanta":0,"worst_us":0,"p95_us":0,"p99_us":0}',
                    b'"summary":{"quanta":1,"worst_us":0,"p95_us":0,"p99_us":0}'),
                self.failed_calibration_record(c, 6, quanta=3, callbacks=1, missed=1).replace(
                    b'"p95_us":100', b'"p95_us":99', 1),
                self.failed_calibration_record(c, 6, quanta=3, callbacks=2, missed=1)):
            with self.assertRaises(ValueError):
                M["parse_calibration_record"](record, c.approved, "Lite", 48000, 128, 1)
        data = json.loads(c.paths["record"].read_bytes())
        del data["cells"][6]
        with self.assertRaisesRegex(ValueError, "invalid calibration cells"):
            M["parse_calibration_record"](json.dumps(data).encode(), c.approved, "Lite", 48000, 128, 1)
        data = json.loads(c.paths["record"].read_bytes())
        data["cells"][6] = data["cells"][5]
        with self.assertRaisesRegex(ValueError, "unexpected or duplicate"):
            M["parse_calibration_record"](json.dumps(data).encode(), c.approved, "Lite", 48000, 128, 1)
        data = json.loads(c.paths["record"].read_bytes())
        failed = json.loads(self.failed_calibration_record(c, 6, quanta=3, callbacks=1).decode())["cells"][6]
        data["cells"][6] = failed
        data["cells"][7] = failed
        with self.assertRaisesRegex(ValueError, "unexpected or duplicate"):
            M["parse_calibration_record"](json.dumps(data).encode(), c.approved, "Lite", 48000, 128, 1)

    def test_failed_four_stream_prefix_accepts_44100_two_quanta_callback_bound(self):
        c = self.fixture(rate=44100)
        record = self.failed_calibration_record(c, 3, quanta=5, callbacks=1, missed=1)
        M["parse_calibration_record"](record, c.approved, "Lite", 44100, 32, 4)
        with self.assertRaisesRegex(ValueError, "failed calibration four-stream"):
            M["parse_calibration_record"](record, c.approved, "Lite", 44100, 128, 4)

    def test_failure_during_second_quantum_of_sixth_44100_callback(self):
        c = self.fixture(rate=44100)
        # Five counted callbacks sent five quanta. The sixth can submit
        # the sixth and refuse the seventh, leaving the counter at five.
        for deliveries in (6, 7):
            data = self.failed_calibration_record(c, 0, callbacks=5, quanta=deliveries, missed=1)
            args = (data, c.approved, "Lite", 96000, 32, 4)
            if deliveries == 6:
                M["parse_calibration_record"](*args)
            else:
                with self.assertRaisesRegex(ValueError, "delivery count"):
                    M["parse_calibration_record"](*args)

    def test_reject_impossible_negative_counts_even_for_unrelated_shapes(self):
        c = self.fixture()
        for index, args in (
                (0, dict(empty=True, callbacks=0, missed=0)),
                (0, dict(empty=True, callbacks=0, missed=1, late=8)),
                (0, dict(empty=True, callbacks=0, missed=376)),
                (6, dict(callbacks=1081, quanta=4324, missed=1, late=13)),
                (6, dict(callbacks=1081, quanta=4324, missed=14)),
                (6, dict(callbacks=1081, quanta=4324, missed=4, late=12)),
                (6, dict(callbacks=1081, quanta=4324, missed=1, invalid=13)),
                (6, dict(callbacks=1081, quanta=4312, missed=13, late=1)),
                (6, dict(callbacks=1081, quanta=4312, missed=13, invalid=12)),
                (6, dict(callbacks=1081, quanta=4312, missed=12, invalid=1)),
                (6, dict(callbacks=1081, quanta=4311, missed=13)),
                (4, dict(callbacks=1, quanta=1, missed=5)),
                (0, dict(callbacks=1, quanta=2, missed=1)),
                (4, dict(callbacks=1, quanta=1, missed=0, late=2)),
                (6, dict(callbacks=1, quanta=3, missed=0, invalid=4)),
                (6, dict(callbacks=112500, quanta=450000, missed=1))):
            with self.subTest(index=index, **args), self.assertRaises(ValueError):
                record = self.failed_calibration_record(c, index, **args)
                M["parse_calibration_record"](record, c.approved, "Lite", 96000, 32, 4)

    def test_negative_zero_return_and_partial_terminal_callback(self):
        c = self.fixture()
        for index, args in (
                (0, dict(empty=True, callbacks=0, missed=1)),
                (0, dict(empty=True, callbacks=0, missed=0, invalid=1)),
                (0, dict(callbacks=1, quanta=1, missed=1)),
                (6, dict(callbacks=0, quanta=2, missed=1)),
                (6, dict(callbacks=0, quanta=3, missed=4, invalid=9)),
                (6, dict(callbacks=0, quanta=3, missed=10)),
                (4, dict(callbacks=1, empty=True, missed=4)),
                (4, dict(callbacks=1, quanta=1, missed=3)),
                (4, dict(callbacks=1, quanta=1, missed=0, invalid=2)),
                (6, dict(callbacks=1081, quanta=4312, missed=13)),
                (6, dict(callbacks=1081, quanta=4324, missed=1, invalid=12, late=12)),
                (6, dict(callbacks=1081, quanta=4324, missed=1, late=8))):
            with self.subTest(index=index, **args):
                record = self.failed_calibration_record(c, index, **args)
                M["parse_calibration_record"](record, c.approved, "Lite", 96000, 32, 4)

    def test_both_holds_cover_every_shape_on_the_exact_host_only(self):
        for lanes in (1, 4):
            for tier in ("Lite", "Full"):
                c = self.fixture(instances=lanes, tier=tier, block=64)
                data = json.loads(c.paths["record"].read_bytes())
                self.assertTrue(all(cell["passed"] for cell in data["cells"]))
                for host, build in (("MacBookPro18,4", "26C62"), ("MacBookPro18,4", "26C63"), ("Mac17,7", "26C62")):
                    data["machine"].update(hardware_model=host, macos_build=build)
                    approved = dict(c.approved, hw_model=host, os_build=build)
                    raw = json.dumps(data).encode()
                    for rate in (44100, 48000, 96000):
                        for block in (32, 64, 128):
                            args = raw, approved, tier, rate, block, lanes
                            with self.subTest(host=host, build=build, tier=tier, rate=rate, block=block, lanes=lanes):
                                if (host, build) == ("MacBookPro18,4", "26C62"):
                                    with self.assertRaisesRegex(ValueError, f"unstable {tier} tier"):
                                        M["parse_calibration_record"](*args)
                                else:
                                    M["parse_calibration_record"](*args)

    def test_nominal_ceiling_uses_both_rounding_orders(self):
        for rate, periods in ((48000, 4), (96000, 8)):
            with self.subTest(rate=rate):
                # One 128-frame model quantum spans 4 or 8 of these callbacks.
                grouped = 5 * ((periods * 32 * 1_000_000_000) // rate)
                steady = 5 * periods * ((32 * 1_000_000_000) // rate)
                self.assertEqual((grouped, steady), (13_333_330, 13_333_320))
                self.assertEqual(M["nominal_budget_ns"](rate, 32), grouped)
        # With conversion the steady promise wins (18 host callbacks).
        self.assertEqual(M["nominal_budget_ns"](44100, 32), 18 * (32 * 1_000_000_000 // 44100))

    def test_worst_single_or_four_with_reserve_and_exact_deadline(self):
        c = self.fixture()
        for hz, budgets in ((44100, (13061214, 13061223, 11609976)),
                            (48000, (13333330, 13333330, 13333330)), (96000, (13333330, 13333330, 13333330))):
            for block, deadline in zip((32, 64, 128), budgets):
                self.assertEqual(M["nominal_budget_ns"](hz, block), deadline)
                for streams in (1, 4):
                    data = json.loads(c.paths["record"].read_bytes())
                    row = next(row for row in data["cells"] if row["host_sample_rate"] == hz
                               and row["instances"] == streams and row["host_block_size"] == (128 if streams == 1 else block))
                    for delta in (0, 1):
                        us = deadline // 1200 + delta
                        row["delivery_us"][0][0] = us
                        row["summary"].update(worst_us=us, p95_us=us, p99_us=us)
                        args = (json.dumps(data).encode(), c.approved, "Lite", hz, block, 1)
                        with self.subTest(rate=hz, block=block, streams=streams, worst=us):
                            if delta:
                                with self.assertRaisesRegex(ValueError, "deadline"):
                                    M["parse_calibration_record"](*args)
                            else:
                                self.assertEqual(M["parse_calibration_record"](*args)["required_ns"], us * 1200)

    def test_record_requires_matching_device_and_nonzero_build_identities(self):
        c = self.fixture()
        for group, key, value in (("gpu", "native_authenticated", False), ("gpu", "native_device_id", 2),
                                  ("gpu", "vendor_id", 2**32), ("sdk", "revision", "0" * 40),
                                  ("sdk", "dawn_revision", "0" * 40), ("sdk", "a2_program_sha256", "0" * 64)):
            data = json.loads(c.paths["record"].read_bytes())
            data[group][key] = value
            with self.subTest(key=key), self.assertRaises(ValueError):
                M["parse_calibration_record"](json.dumps(data).encode(), c.approved, "Lite", 48000, 128, 1)

    def test_record_has_an_independent_pin_even_when_capture_is_repinned(self):
        c = self.fixture()
        record = c.paths["record"]
        before = digest(record.read_bytes())
        change(record, "Fixture GPU", "Another GPU")
        after = digest(record.read_bytes())
        change(c.paths["log"], before, after)
        c.approved["rows"][0]["record_sha256"] = after
        c.pin_files()
        with self.assertRaisesRegex(ValueError, "independent record"):
            c.check()
        receipt = c.check(expected_record_sha256=after)["calibration"]
        self.assertEqual(receipt["sdk"]["revision"], "1" * 40)
        self.assertEqual(receipt["gpu"]["name"], "Another GPU")
        self.assertEqual(receipt["model"]["kind"], "lite")
        self.assertEqual(receipt["machine"]["hardware_model"], "Mac16,1")
        self.assertEqual(receipt["streams"], 4)

    def test_explicit_synthetic_record_is_rejected_even_when_repinned(self):
        c = self.fixture()
        record = c.paths["record"]
        old = digest(record.read_bytes())
        replacement = json.loads(record.read_text())
        replacement["synthetic"] = True
        record.write_text(json.dumps(replacement, separators=(",", ":")) + "\n")
        new = digest(record.read_bytes())
        change(c.paths["log"], old, new)
        c.approved["rows"][0]["record_sha256"] = new
        c.pin_files()
        with self.assertRaisesRegex(ValueError, "synthetic calibration"):
            c.check()

    def test_repinned_unmarked_fake_calibration_never_reports_active_delivery(self):
        c = self.fixture()
        record = c.paths["record"]
        record.write_text('{"fixture":"offline test bytes"}\n')
        fake = digest(record.read_bytes())
        change(c.paths["log"], c.approved["sha256"]["record"], fake)
        c.approved["rows"][0]["record_sha256"] = fake
        c.pin_files()
        with self.assertRaisesRegex(ValueError, "calibration record schema"):
            c.check()

    def test_selected_identity_matches_exact_embedded_child(self):
        c = self.fixture(child=2)
        report = c.check()
        child = json.loads(c.paths["serialized_model"].read_bytes())["config"]["submodels"][2]["model"]
        raw = json.dumps(child, separators=(",", ":")).encode()
        self.assertEqual(report["model_identity"]["raw_child_sha256"], digest(raw))
        self.assertRegex(report["model_identity"]["model_id"], r"^tone3000-a2-lite-2-[a-f0-9]{64}$")

    def test_model_byte_limit_applies_before_json_and_hash(self):
        c = self.fixture()
        for key in ("model", "serialized_model"):
            with self.subTest(key=key):
                original = c.paths[key].read_bytes()
                with c.paths[key].open("r+b") as file:
                    file.truncate(MAX_NAM_BYTES + 1)
                with self.assertRaisesRegex(ValueError, "evidence too large"):
                    c.check()
                c.paths[key].write_bytes(original)

    def test_source_sibling_swap_is_rejected_even_when_source_pin_is_repinned(self):
        c = self.fixture()
        model = json.loads(c.paths["model"].read_text())
        model["config"]["submodels"][0], model["config"]["submodels"][2] = (
            model["config"]["submodels"][2], model["config"]["submodels"][0])
        c.paths["model"].write_text(json.dumps(model, separators=(",", ":")))
        c.pin_files()
        with self.assertRaisesRegex(ValueError, "source model bytes differ"):
            c.check()

    def test_selected_child_wrong_tier_is_rejected_from_serialized_nam(self):
        c = self.fixture()
        model = json.loads(c.paths["model"].read_text())
        model["config"]["submodels"][0]["model"] = make_child(8)
        replacement = json.dumps(model, separators=(",", ":")).encode()
        old_sha = digest(c.paths["serialized_model"].read_bytes())
        c.paths["model"].write_bytes(replacement)
        c.paths["serialized_model"].write_bytes(replacement)
        new_sha = digest(replacement)
        for path in (c.paths["log"], c.paths["cpu_log"], c.control_logs[0]):
            change(path, old_sha, new_sha)
        for row in c.approved["rows"]:
            row["serialized_model_sha256"] = new_sha
        c.pin_files()
        with self.assertRaisesRegex(ValueError, "requested tier"):
            c.check()

    def test_isolated_control_pacing_is_independent_of_cpu_reference(self):
        c = self.fixture()
        path = c.control_logs[0]
        original = path.read_text()
        summary = c.paths["log"].read_text().splitlines()[2] + "\n"
        path.write_text(summary + original)
        c.pin_files()
        c.check()
        for invalid in (summary * 2, summary.replace("misses=0", "misses=1"),
                        summary.replace("start_delay_ns=100", "start_delay_ns=3000000")):
            with self.subTest(summary=invalid), self.assertRaises(ValueError):
                path.write_text(invalid + original)
                c.pin_files()
                c.check()

    def test_converted_rates_matched_reference_and_filter_tail(self):
        # At 5056 host frames the 44.1k converter has emitted 5504
        # model frames, one more than truncating the nominal ratio.
        for rate, frames, quanta, added, total in [(44100, 5056, 43, 706, 735), (96000, 3840, 15, 1536, 1612)]:
            with self.subTest(rate=rate):
                c = self.fixture(rate=rate, block=64, frames=frames, quanta=quanta)
                report = c.check()
                self.assertEqual(report["fixture"]["latency_samples"], total)
                self.assertEqual(report["fixture"]["added_latency_samples"], added)
                self.assertEqual(report["fixture"]["gpu_blocks_per_instance"], quanta - 5)
                self.assertEqual(report["audio"][0]["frames_compared"], frames)
                self.assertEqual(report["audio"][0]["alignment_frames"], 0)
                clean = c.gpu[0].read_bytes()
                c.gpu[0].write_bytes(clean[:-4] + struct.pack("<f", 0))
                refresh_output_event(c, 0, gpu=True)
                c.pin_files()
                with self.assertRaisesRegex(ValueError, "parity"):
                    c.check()
                c.gpu[0].write_bytes(clean)
                refresh_output_event(c, 0, gpu=True)
                change(c.paths["log"], f"added_latency_samples={added}", f"added_latency_samples={total}")
                c.pin_files()
                with self.assertRaisesRegex(ValueError, "added latency"):
                    c.check()

    def test_converted_quanta_follow_resampler_phase_and_callback_cap(self):
        # Independent callback simulation of ResamplingContainer::Reset /
        # ProcessBlock and LanczosResampler::PopBlock, with A=12.
        for rate in (44100, 96000):
            middle = int(14 + 48000 / rate)
            prefill = int(14 + middle * rate / 48000)
            for block in (32, 64, 128):
                phase = prefill * 48000 - middle * rate
                emitted = 0
                for n in range(1, 601):
                    phase += block * 48000
                    for _ in range((block * 48000 + rate - 1) // rate):
                        if phase <= 13 * 48000:
                            break
                        emitted += 1
                        phase -= rate
                    self.assertEqual(M["model_quanta"](n * block, rate, block), emitted // 128)

    def test_converted_startup_silence_and_first_reachable_return_tap(self):
        # Start with 15 or 14 warmup samples, then 768 zero delay samples.
        # Independently walk the 24 taps at each rational return phase.
        for rate, quanta, warmup, first in ((44100, 16, 15, 710), (96000, 7, 14, 1542)):
            c = self.fixture(rate=rate, quanta=quanta)
            self.assertEqual(next(f for f in range(c.args["latency"])
                                  if 768 + warmup in range(f * 48000 // rate - 12,
                                                          f * 48000 // rate + 12)), first)
            clean = c.cpu[0].read_bytes()
            for frame, pair, role in ((first, (1e-8, -1e-8), "both"), (0, (.75, -.75), "both"),
                                      (first - 1, (1e-8, 0), "both"), (first - 1, (0, -1e-8), "both"),
                                      (first - 1, (1e-8, 0), "cpu"), (first - 1, (0, -1e-8), "gpu")):
                with self.subTest(rate=rate, frame=frame, pair=pair, role=role):
                    changed = bytearray(clean)
                    struct.pack_into("<ff", changed, 44 + frame * 8, *pair)
                    for files in (c.cpu, c.controls):
                        files[0].write_bytes(clean if role == "gpu" else changed)
                    c.gpu[0].write_bytes(clean if role == "cpu" else changed)
                    refresh_output_event(c, 0, cpu=True)
                    refresh_output_event(c, 0, control=True)
                    refresh_output_event(c, 0, gpu=True)
                    c.pin_files()
                    if frame == first:
                        self.assertTrue(c.check()["audio"][0]["exact_match"])
                    else:
                        with self.assertRaisesRegex(ValueError, "startup padding"):
                            c.check()

    def test_two_active_stages_are_refused_for_one_and_four_instances(self):
        for instances in (1, 4):
            with self.subTest(instances=instances):
                c = self.fixture(instances=instances, stages=2)
                with self.assertRaisesRegex(ValueError, "exactly one active A2 stage per lane"):
                    c.check()

    def test_missing_partial_duplicate_and_contradictory_telemetry(self):
        c = self.fixture(instances=4)
        log = c.paths["log"]
        lines = log.read_text().splitlines()
        extras = ["gpu_blocks=10 fallback_blocks=1", "fallback_blocks=1", "protected_cpu_blocks=1",
                  "dropout_blocks=1", "a2_admission index=2", "instance_gpu index=0 fallback=1",
                  "instances=4 total_fallback_blocks=1", "callback_overruns=", "host_rate=48000",
                  "scheduled_deadline_misses=1", "a2_refusal=wrong_model", "GPU unavailable: refused",
                  lines[3] + " fallback_blocks=0", lines[4] + " provider_admitted=0"]
        for line in extras + lines:
            with self.subTest(extra=line), self.assertRaises(ValueError):
                log.write_text("\n".join(lines + [line]) + "\n")
                c.pin_files()
                c.check()
        for i in range(len(lines)):
            with self.subTest(missing=lines[i]), self.assertRaises(ValueError):
                log.write_text("\n".join(lines[:i] + lines[i + 1:]) + "\n")
                c.pin_files()
                c.check()

    def test_exact_primary_lane_and_aggregate_counts_and_status(self):
        c = self.fixture(instances=4)
        path = c.paths["log"]
        original = path.read_text()
        for before, after in (
                ("gpu_blocks=10", "gpu_blocks=0"), ("gpu_blocks=10", "gpu_blocks=999999"),
                ("gpu_blocks=10", "gpu_blocks=9"), ("completed_blocks=11", "completed_blocks=9"),
                ("completed_blocks=11", "completed_blocks=16"), ("recovery_reason=0", "recovery_reason=1"),
                ("fallback_blocks=0", "fallback_blocks=1"), ("gpu_stages=1", "gpu_stages=0"),
                ("a2_lite_stages=1", "a2_lite_stages=0"), ("a2_full_stages=0", "a2_full_stages=1"),
                ("a2_refusal=none", "a2_refusal=no_record"), ("active_a2_gpu_stages=1", "active_a2_gpu_stages=0"),
                ("total_latency_samples=768", "total_latency_samples=512"),
                ("provider_admitted=1", "provider_admitted=0"), ("tier=Lite", "tier=Full"),
                ("index=3 stages=1", "index=2 stages=1"), ("index=3 input_sha256", "index=1 input_sha256"),
                ("blocks=10 fallback=0", "blocks=11 fallback=0"), ("fallback=0", "fallback=1"),
                ("gpu_instances=4", "gpu_instances=3"), ("total_gpu_blocks=40", "total_gpu_blocks=39"),
                ("total_fallback_blocks=0", "total_fallback_blocks=1"),
                ("total_fallback_blocks=0 callback_overruns=0", "total_fallback_blocks=0 callback_overruns=1"),
                ("scheduled_deadline_misses=0", "scheduled_deadline_misses=1"),
                ("max_completion_lateness_ns=0", "max_completion_lateness_ns=1"),
                ("callback_overruns=0", "callback_overruns=1"),
                ("max_callback_start_delay_ns=100", "max_callback_start_delay_ns=0")):
            with self.subTest(after=after):
                path.write_text(original)
                change(path, before, after)
                c.pin_files()
                with self.assertRaises(ValueError):
                    c.check()

    def test_each_protection_counter_in_its_renderer_position(self):
        c = self.fixture(instances=4)
        for key in ("cpu_log", "log"):
            path = c.paths[key]
            original = path.read_text()
            # Protection follows completed_blocks on an instance row, not
            # fallback. A malformed row would never exercise the counter gate.
            markers = ["completed_blocks=0" if key == "cpu_log" else "completed_blocks=11",
                       "total_fallback_blocks=0 callback_overruns=0"]
            if key == "log":
                markers.append("added_latency_samples=768")
            for marker, (dropouts, protected) in itertools.product(markers, ((1, 0), (0, 1))):
                with self.subTest(role=key, marker=marker, dropouts=dropouts, protected=protected):
                    prefix = "total_" if marker.startswith("total_") else ""
                    counters = f" {prefix}dropout_blocks={dropouts} {prefix}protected_cpu_blocks={protected}"
                    # Use the last match to target the final instance instead
                    # of the primary snapshot, which also reports completions.
                    before, found, after = original.rpartition(marker)
                    self.assertTrue(found)
                    path.write_text(before + marker + counters + after)
                    c.pin_files()
                    with self.assertRaisesRegex(ValueError, "protected/fallback"):
                        c.check()
            path.write_text(original)

    def test_every_gpu_lane_reports_bounded_worker_completion(self):
        c = self.fixture(instances=4)
        report = c.check()
        self.assertEqual([row["completed"] for row in report["delivery"]["instances"]], [11] * 4)

        path = c.paths["log"]
        original = path.read_text()
        path.write_text(original.replace(
            "instance_gpu index=1 stages=1 blocks=10 fallback=0 completed_blocks=11",
            "instance_gpu index=1 stages=1 blocks=10 fallback=0 completed_blocks=15", 1))
        c.pin_files()
        c.check()
        path.write_text(original.replace(
            "instance_gpu index=1 stages=1 blocks=10 fallback=0 completed_blocks=11",
            "instance_gpu index=1 stages=1 blocks=10 fallback=0 completed_blocks=16", 1))
        c.pin_files()
        with self.assertRaisesRegex(ValueError, "invalid instance row"):
            c.check()

    def test_all_lane_completion_bounds_and_primary_snapshot_order(self):
        c = self.fixture(instances=4)
        for key, invalid in (("cpu_log", (1, 15)), ("log", (9, 16))):
            path = c.paths[key]
            original = path.read_text()
            for lane, completed in itertools.product(range(4), invalid):
                with self.subTest(role=key, lane=lane, completed=completed):
                    text, count = re.subn(rf"(instance_gpu index={lane} .*?completed_blocks=)\d+",
                                          rf"\g<1>{completed}", original)
                    self.assertEqual(count, 1)
                    path.write_text(text)
                    c.pin_files()
                    with self.assertRaisesRegex(ValueError, f"invalid instance row {lane}"):
                        c.check()
            path.write_text(original)
        # Both counts are in range. Only instance zero is a later snapshot
        # of the same worker. The other workers may still be at 11.
        path = c.paths["log"]
        original = path.read_text()
        for primary, later in ((15, 11), (11, 10), (10, 15), (15, 15)):
            with self.subTest(primary=primary, later=later):
                text = original.replace("completed_blocks=11 recovery", f"completed_blocks={primary} recovery")
                text = text.replace("fallback=0 completed_blocks=11", f"fallback=0 completed_blocks={later}", 1)
                path.write_text(text)
                c.pin_files()
                if later < primary:
                    with self.assertRaisesRegex(ValueError, "decreased"):
                        c.check()
                else:
                    self.assertEqual(c.check()["delivery"]["instances"][0]["completed"], later)

    def test_neighboring_gpu_mix_is_rejected_with_independent_lane_excitation(self):
        c = self.fixture(instances=4)
        left = c.gpu[1].read_bytes()
        right = c.gpu[3].read_bytes()
        mixed = bytearray(left)
        for offset in range(44, len(mixed), 4):
            a = struct.unpack_from("<f", left, offset)[0]
            b = struct.unpack_from("<f", right, offset)[0]
            struct.pack_into("<f", mixed, offset, (a + b) / 2)
        c.gpu[2].write_bytes(mixed)
        refresh_output_event(c, 2, gpu=True)
        c.pin_files()
        with self.assertRaises(ValueError):
            c.check()

    def test_paced_isolated_trace_row_is_accepted_and_checked(self):
        c = self.fixture()
        path = c.control_logs[0]
        summary = c.paths["log"].read_text().splitlines()[2]
        trace = (f"a2_timing_trace role=isolated callback_count=15 "
                 f"timing_sha256={digest(c.paths['timing'].read_bytes())} "
                 f"deadline_sha256={digest(c.paths['deadline'].read_bytes())}")
        path.write_text(summary + "\n" + path.read_text() + trace + "\n")
        c.pin_files()
        self.assertEqual(c.check()["audio"][0]["control_selection"]["role"], "isolated")

        path.write_text(path.read_text().replace("callback_count=15", "callback_count=12", 1))
        c.pin_files()
        with self.assertRaisesRegex(ValueError, "timing trace"):
            c.check()

    def test_isolated_trace_requires_one_clean_deadline(self):
        c = self.fixture(instances=4)
        path = c.control_logs[3]
        trace, summary = c.paths["log"].read_text().splitlines()[1:3]
        paced = path.read_text() + trace.replace("role=admission", "role=isolated") + "\n"
        for rows in ([], [summary, summary], [summary.replace("misses=0", "misses=1")],
                     [summary.replace("lateness_ns=0", "lateness_ns=1")]):
            with self.subTest(rows=rows):
                path.write_text(paced + "".join(row + "\n" for row in rows))
                c.pin_files()
                with self.assertRaisesRegex(ValueError, "deadline row|late callback"):
                    c.check()

    def test_isolated_start_must_leave_time_to_render_in_every_cell(self):
        rates = ((44100, 16), (48000, 15), (96000, 7))
        for (rate, quanta), block, tier, instances in itertools.product(rates, (32, 64, 128), ("Lite", "Full"), (1, 4)):
            with self.subTest(rate=rate, block=block, tier=tier, instances=instances):
                c = self.fixture(rate=rate, quanta=quanta, block=block, tier=tier, instances=instances)
                path = c.control_logs[-1]
                # The renderer subtracts truncated absolute times. Synthesize
                # 1 ns callbacks finishing on their exact rounded deadlines.
                budgets = [int(row.split()[2]) for row in c.paths["deadline"].read_text().splitlines()]
                timings = b"1\n" * len(budgets)
                deadlines = "".join(f"1 {ns - 1} {ns} 0\n" for ns in budgets).encode()
                trace = (f"a2_timing_trace role=isolated callback_count={len(budgets)} "
                         f"timing_sha256={digest(timings)} deadline_sha256={digest(deadlines)}\n")
                longest = max(budgets)
                summary = (f"scheduled_deadline_misses=0 max_callback_start_delay_ns={longest - 1} "
                           "max_completion_lateness_ns=0\n")
                path.write_text(summary + path.read_text() + trace)
                c.pin_files()
                self.assertTrue(c.check()["claims"]["active_a2_delivery"])
                change(path, f"start_delay_ns={longest - 1}", f"start_delay_ns={longest}")
                c.pin_files()
                with self.assertRaisesRegex(ValueError, "start delay"):
                    c.check()

    def test_control_event_role_and_payload_identity_are_required(self):
        c = self.fixture()
        path = c.control_logs[0]
        original = path.read_text()
        path.write_text(original.replace("a2_control index=0 role=isolated",
                                        "a2_control index=0 role=reference", 1))
        c.pin_files()
        with self.assertRaisesRegex(ValueError, "control selection"):
            c.check()

        c = self.fixture()
        path = c.control_logs[0]
        path.write_text(re.sub(r"output_sha256=[0-9a-f]{64}", "output_sha256=" + "0" * 64,
                               path.read_text(), count=1))
        c.pin_files()
        with self.assertRaisesRegex(ValueError, "buffer identity"):
            c.check()

    def test_counts_cannot_be_chosen_by_caller(self):
        c = self.fixture()
        for key, value in (("expected_blocks", 0), ("expected_blocks", 999999), ("expected_blocks", 9),
                           ("latency", 512), ("expected_stages", 0), ("expected_stages", 2),
                           ("expected_stages", True),
                           ("block", 16), ("rate", 44100), ("tier", "Full"), ("instances", 2)):
            with self.subTest(key=key, value=value), self.assertRaises(ValueError):
                c.check(**{key: value})
        for completed in (10, 15):
            c = self.fixture()
            change(c.paths["log"], "completed_blocks=11", f"completed_blocks={completed}")
            c.pin_files()
            self.assertEqual(c.check()["delivery"]["delivery"]["completed"], completed)
    def test_timing_budget_start_slack_and_duration(self):
        c = self.fixture()
        for key in ("timing", "deadline"):
            with self.assertRaisesRegex(ValueError, "required"):
                c.check(**{key: None})
        for key, row in (("deadline", "52000 30 2666666 0"),
                         ("deadline", "52000 30 2666667 2614637"),
                         ("deadline", "52000 -1 2666666 2614667"),
                         ("deadline", "52001 30 2666666 2614635"),
                         ("deadline", "52000 2614667 2666666 -1"),
                         ("deadline", "52000 30 2666666"),
                         ("timing", "-1"), ("timing", "0"), ("timing", "52000 52000"),
                         ("deadline", None), ("timing", None)):
            path = c.paths[key]
            original = path.read_text()
            with self.subTest(row=row):
                path.write_text(("" if row is None else row + "\n") + original.split("\n", 1)[1])
                c.pin_files()
                with self.assertRaisesRegex(ValueError, "callback|row count"):
                    c.check()
                path.write_text(original)

    def test_paced_cpu_requires_separate_matching_sidecars(self):
        c = self.fixture(instances=4)
        cpu = c.paths["cpu_log"]
        original = cpu.read_text()
        cpu.write_text(c.paths["log"].read_text().splitlines()[2] + "\n" + original)
        c.pin_files()
        with self.assertRaisesRegex(ValueError, "unexpected renderer row"):
            c.check()
        cpu.write_text(original)
        for key in ("timing", "deadline"):
            path = cpu.parent / f"cpu_{key}"
            path.write_bytes(c.paths[key].read_bytes())
            c.paths[f"cpu_{key}"] = c.args[f"cpu_{key}"] = path
        cpu_trace = (f"a2_timing_trace role=reference callback_count=15 "
                     f"timing_sha256={digest(c.paths['cpu_timing'].read_bytes())} "
                     f"deadline_sha256={digest(c.paths['cpu_deadline'].read_bytes())}")
        cpu.write_text(cpu.read_text() + "scheduled_deadline_misses=0 max_callback_start_delay_ns=100 "
                       "max_completion_lateness_ns=0\n" + cpu_trace + "\n")
        c.pin_files()
        self.assertEqual(c.check()["cpu_reference"]["timing"]["callback_count"], 15)
        with self.assertRaisesRegex(ValueError, "together"):
            c.check(cpu_deadline=None)
        with self.assertRaisesRegex(ValueError, "reused"):
            c.check(cpu_timing=c.paths["timing"])
        change(cpu, "max_callback_start_delay_ns=100", "max_callback_start_delay_ns=0")
        c.pin_files()
        with self.assertRaisesRegex(ValueError, "cpu_timing maximum"):
            c.check()

    def test_exact_deadline_allowed_but_unrounded_overrun_rejected(self):
        c = self.fixture()
        # The second callback has a 2666667 ns rounded budget.
        change(c.paths["timing"], "52001\n", "2666567\n")
        change(c.paths["deadline"], "52001 100 2666667 2614566", "2666567 100 2666667 0")
        refresh_timing_trace(c)
        c.pin_files()
        self.assertEqual(c.check()["timing"]["minimum_callback_slack_ns"], 0)
        change(c.paths["timing"], "2666567\n", "2666667\n")
        change(c.paths["deadline"], "2666567 100", "2666667 0")
        change(c.paths["log"], "max_callback_start_delay_ns=100", "max_callback_start_delay_ns=30")
        refresh_timing_trace(c)
        c.pin_files()
        with self.assertRaisesRegex(ValueError, "late callback"):
            c.check()

    def test_independently_pinned_files(self):
        c = self.fixture()
        for key, path in list(c.paths.items()) + [("cpu_0", c.cpu[0]), ("gpu_0", c.gpu[0]),
                                                ("control_0", c.controls[0]), ("control_log_0", c.control_logs[0])]:
            original = path.read_bytes()
            with self.subTest(key=key):
                path.write_bytes(b"replacement bytes")
                with self.assertRaisesRegex(ValueError, key + " hash mismatch"):
                    c.check()
                path.write_bytes(original)
        with self.assertRaisesRegex(ValueError, "invalid SHA"):
            c.check(manifest_sha256=None)
        with self.assertRaisesRegex(ValueError, "required"):
            c.check(manifest=None)

    def test_consistent_replacement_manifest_record_log_not_approved(self):
        c = self.fixture()
        original_pin = c.args["manifest_sha256"]
        record = c.paths["record"]
        old = digest(record.read_bytes())
        record.write_text('{"replacement":true}')
        new = digest(record.read_bytes())
        change(c.paths["log"], old, new)
        c.approved["rows"][0]["record_sha256"] = new
        c.pin_files()
        with self.assertRaisesRegex(ValueError, "admission_manifest hash mismatch"):
            c.check(manifest_sha256=original_pin)

    def test_pinned_record_with_nested_duplicate_is_rejected(self):
        c = self.fixture()
        record = c.paths["record"]
        old = digest(record.read_bytes())
        record.write_text('{"cells":[{"allowed":false,"allowed":true}]}')
        new = digest(record.read_bytes())
        change(c.paths["log"], old, new)
        c.approved["rows"][0]["record_sha256"] = new
        c.pin_files()
        with self.assertRaisesRegex(ValueError, "duplicate JSON key"):
            c.check()

    def test_strict_json_and_typed_schema(self):
        c = self.fixture()
        original = c.manifest.read_text()
        for key in ("frames", "provider_admitted", "record", "model"):
            with self.subTest(duplicate=key):
                c.pin_manifest(original.replace(f'"{key}":', f'"{key}": 0, "{key}":', 1))
                with self.assertRaisesRegex(ValueError, "duplicate JSON key"):
                    c.check()
        for invalid in ("NaN", "-Infinity", "Infinity", "1e999"):
            c.pin_manifest(original.replace("1920", invalid))
            with self.assertRaisesRegex(ValueError, "nonfinite"):
                c.check()
        for field, value in (("frames", 1920.0), ("instances", True), ("gpu_stages", True),
                             ("index", False), ("provider_admitted", 1), ("provider_admitted", False),
                             ("serialized_model_sha256", "0" * 64), ("record_sha256", "0" * 64),
                             ("hw_model", "Mac16"), ("os_build", "25a123"), ("hw_model", "M" * 61 + "1,2"),
                             ("unexpected", 1), ("sha256", {})):
            obj = json.loads(original)
            target = obj["rows"][0] if field in obj["rows"][0] else obj
            target[field] = value
            c.pin_manifest(json.dumps(obj))
            with self.subTest(field=field), self.assertRaises(ValueError):
                c.check()

    def test_record_id_uses_exact_host_build_and_tier(self):
        for name in ("record.json", "Mac16,1-25A123b-full.json", "Mac16,2-25A123b-lite.json",
                     "Mac16,1-25A123b-Lite.json", "../Mac16,1-25A123b-lite.json"):
            with self.subTest(name=name):
                c = self.fixture()
                row = c.approved["rows"][0]
                change(c.paths["log"], row["record_filename"], name)
                row["record_filename"] = name
                c.pin_files()
                with self.assertRaisesRegex(ValueError, "admission identity"):
                    c.check()

    def test_aliases_copies_swaps_and_wrong_control_gains(self):
        c = self.fixture(instances=4)
        with self.assertRaises(ValueError):
            c.check(cpu_outputs=[c.cpu[0]] * 4, gpu_outputs=[c.cpu[0]] * 4)
        with self.assertRaisesRegex(ValueError, "reused"):
            c.check(gpu_outputs=c.cpu)
        with self.assertRaisesRegex(ValueError, "reused"):
            c.check(cpu_controls=c.cpu)
        link = c.manifest.parent / "alias.wav"
        os.link(c.cpu[-1], link)
        with self.assertRaisesRegex(ValueError, "reused"):
            c.check(gpu_outputs=c.gpu[:3] + [link])
        with self.assertRaisesRegex(ValueError, "hash mismatch"):
            c.check(cpu_controls=list(reversed(c.controls)))
        with self.assertRaisesRegex(ValueError, "hash mismatch"):
            c.check(gpu_outputs=list(reversed(c.gpu)))
        with self.assertRaisesRegex(ValueError, "per lane"):
            c.check(cpu_controls=c.controls[:3])
        c.approved["rows"][2]["control_input_sha256"] = "0" * 64
        c.pin_manifest()
        with self.assertRaisesRegex(ValueError, "control stimulus"):
            c.check()
        c = self.fixture(instances=4)
        c.controls[-1].write_bytes(c.controls[0].read_bytes())
        c.pin_files()
        with self.assertRaisesRegex(ValueError, "isolated control"):
            c.check()
        for files in (c.cpu, c.controls, c.gpu):
            files[-1].write_bytes(files[0].read_bytes())
        c.pin_files()
        with self.assertRaisesRegex(ValueError, "duplicate lane"):
            c.check()

    def test_strict_renderer_format_and_common_length(self):
        c = self.fixture(instances=4)
        path = c.gpu[3]
        original = path.read_bytes()
        for offset, replacement in ((0, b"RIFX"), (4, struct.pack("<I", len(original))),
                                    (8, b"FAIL"), (16, b"\x12"), (20, b"\x01"), (22, b"\x01"),
                                    (24, struct.pack("<I", 96000)), (28, b"\x01"), (32, b"\x04"),
                                    (34, b"\x10"), (36, b"junk"), (40, b"\x01"),
                                    (44, struct.pack("<f", float("nan"))),
                                    (len(original) - 4, struct.pack("<f", float("inf")))):
            with self.subTest(offset=offset):
                path.write_bytes(original[:offset] + replacement + original[offset + len(replacement):])
                c.pin_files()
                with self.assertRaisesRegex(ValueError, "WAV"):
                    c.check()
        for data in (original[:-1], original + b"x", original[:40], wav(48000, 1792, [(786, 1, 1)])):
            path.write_bytes(data)
            c.pin_files()
            with self.assertRaisesRegex(ValueError, "WAV"):
                c.check()

    def test_alignment_start_and_final_stereo_sample(self):
        for delayed, shift in ((True, 0), (False, 768)):
            c = self.fixture(delayed=delayed)
            audio = c.check(alignment=shift)["audio"][0]
            self.assertEqual(audio["frames_compared"], 1920)
            self.assertEqual(audio["aligned_pair_frames"], 1920 - shift)
            self.assertEqual(audio["cpu_suffix_padding_frames"], shift)
            self.assertTrue(audio["exact_match"])
            with self.assertRaisesRegex(ValueError, "alignment"):
                c.check(alignment=shift + 1)
            gpu = c.gpu[0]
            clean = gpu.read_bytes()
            for sample in (0, 1, 2 * 780, 2 * 780 + 1, 2 * 1920 - 2, 2 * 1920 - 1):
                with self.subTest(delayed=delayed, sample=sample):
                    corrupt = bytearray(clean)
                    struct.pack_into("<f", corrupt, 44 + sample * 4, .75)
                    gpu.write_bytes(corrupt)
                    refresh_output_event(c, 0, gpu=True)
                    c.pin_files()
                    with self.assertRaisesRegex(ValueError, "padding|parity"):
                        c.check()
            gpu.write_bytes(clean)
            refresh_output_event(c, 0, gpu=True)
            if not delayed:
                for path in (c.cpu[0], c.controls[0]):
                    path.write_bytes(path.read_bytes()[:-4] + struct.pack("<f", .000001))
                c.pin_files()
                with self.assertRaisesRegex(ValueError, "uncompared CPU tail"):
                    c.check()

    def test_nonzero_residual_and_channel_threshold(self):
        c = self.fixture()
        data = bytearray(c.gpu[0].read_bytes())
        for error in (1e-5, 2e-5):
            struct.pack_into("<f", data, len(data) - 4, -1 / 4096 + error)
            c.gpu[0].write_bytes(data)
            refresh_output_event(c, 0, gpu=True)
            c.pin_files()
            if error == 1e-5:
                audio = c.check()["audio"][0]
                self.assertFalse(audio["exact_match"])
                self.assertAlmostEqual(audio["peak_residual_dbfs"], -100, places=3)
                self.assertIsNone(audio["channel_peak_residual_dbfs"][0])
            else:
                with self.assertRaisesRegex(ValueError, "per-channel parity"):
                    c.check()

    def test_numerically_identical_lanes_with_signed_zero_are_ambiguous(self):
        c = self.fixture(instances=4)
        for i in range(4):
            data = bytearray(c.cpu[0].read_bytes())
            # Keep every lane numerically equal while making its byte digest
            # distinct. The old digest-only uniqueness gate accepted this.
            struct.pack_into("<f", data, 44 + i * 4, -0.0 if i else 0.0)
            for path in (c.cpu[i], c.controls[i], c.gpu[i]):
                path.write_bytes(data)
        c.pin_files()
        with self.assertRaisesRegex(ValueError, "ambiguous lane assignment"):
            c.check()

    def test_swapped_near_threshold_gpu_lanes_are_ambiguous(self):
        c = self.fixture(instances=4)
        delay = c.args["latency"]
        gains = [1, .875, .75, .625]
        for i, gain in enumerate(gains):
            data = wav(48000, 1920, [
                (delay + 12, 0.00008 * gain, -0.00004 * gain),
                (1919, 0.00008 * gain / 8192, -0.00004 * gain / 8192),
            ])
            for path in (c.cpu[i], c.controls[i], c.gpu[i]):
                path.write_bytes(data)
        gpu0, gpu1 = c.gpu[0].read_bytes(), c.gpu[1].read_bytes()
        c.gpu[0].write_bytes(gpu1)
        c.gpu[1].write_bytes(gpu0)
        c.pin_files()
        with self.assertRaisesRegex(ValueError, "ambiguous lane assignment"):
            c.check()

    def test_cpu_status_and_alignment_cannot_be_self_selected(self):
        for before, after in (("reference_chain_delay=768", "reference_chain_delay=0"),
                              ("gpu_stages=0", "gpu_stages=1"), ("total_latency_samples=0", "total_latency_samples=768"),
                              ("active_a2_gpu_stages=0", "active_a2_gpu_stages=1")):
            c = self.fixture()
            change(c.paths["cpu_log"], before, after)
            c.pin_files()
            with self.assertRaisesRegex(ValueError, "host rate"):
                c.check()
        c = self.fixture()
        c.approved["cpu_reference_chain_delay"] = 512
        c.pin_manifest()
        with self.assertRaisesRegex(ValueError, "matched CPU"):
            c.check()

    def test_silent_and_insufficient_audio(self):
        c = self.fixture()
        for events in ([], [(856, 0, 1)], [(856, 1, 0)]):
            for path in (c.cpu[0], c.gpu[0], c.controls[0]):
                path.write_bytes(wav(48000, 1920, events))
            refresh_output_event(c, 0, gpu=True)
            refresh_output_event(c, 0, cpu=True)
            refresh_output_event(c, 0, control=True)
            c.pin_files()
            with self.assertRaisesRegex(ValueError, "silent"):
                c.check()
        for frames in (2, 768, 800, 1919):
            c.approved["frames"] = frames
            c.pin_manifest()
            with self.assertRaisesRegex(ValueError, "comparison interval"):
                c.check()
        c = self.fixture()
        c.paths["input"].write_bytes(wav(48000, 1920, [(1919, .25, .125)]))
        c.pin_files()
        with self.assertRaisesRegex(ValueError, "input tail padding"):
            c.check()

    def test_cli_repeated_options_cannot_override_assertions(self):
        c = self.fixture()
        c.args["alignment"] = 0
        for option, wrong in (("--expected-child-index", "2"), ("--expected-record-sha256", "a" * 64),
                              ("--manifest-sha256", "b" * 64), ("--rate", "96000"),
                              ("--latency-samples", "767"), ("--gpu-blocks-per-instance", "11"),
                              ("--gpu-stages", "2"), ("--alignment-frames", "768"),
                              ("--cpu-output", "wrong.wav"), ("--report", "unused.json")):
            for form in ("split", "equals", "mixed", "same"):
                report = c.manifest.parent / f"{option}-{form}.json"
                argv = c.cli_args(report)
                i = argv.index(option)
                if form == "split":
                    argv[i:i] = [option, wrong]
                elif form == "equals":
                    argv[i:i + 2] = [f"{option}={wrong}", f"{option}={argv[i + 1]}"]
                elif form == "mixed":
                    argv[i:i] = [f"{option}={wrong}"]
                else:
                    argv[i:i] = [f"{option}={argv[i + 1]}"]
                with self.subTest(option=option, form=form), patch.object(sys, "argv", argv), \
                        contextlib.redirect_stderr(io.StringIO()) as err, contextlib.redirect_stdout(io.StringIO()):
                    with self.assertRaises(SystemExit) as raised:
                        M["main"]()
                    self.assertEqual(raised.exception.code, 2)
                    self.assertIn(option, err.getvalue())
                    self.assertIn("duplicate", err.getvalue())
                    self.assertFalse(report.exists())

    def test_cli_four_lane_lists_and_single_equals_assertions(self):
        c = self.fixture(instances=4, tier="Full")
        report = c.manifest.parent / "report.json"
        argv = c.cli_args(report)
        for option in ("--expected-child-index", "--expected-record-sha256", "--manifest-sha256"):
            i = argv.index(option)
            argv[i:i + 2] = [f"{option}={argv[i + 1]}"]
        with patch.object(sys, "argv", argv), contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(M["main"](), 0)
        self.assertEqual(json.loads(report.read_text()), c.check())

    def test_cli_strict_report_and_no_report_on_hold(self):
        c = self.fixture()
        report = c.manifest.parent / "report.json"
        argv = c.cli_args(report)
        start = argv.index("--expected-child-index")
        with patch.object(sys, "argv", argv[:start] + argv[start + 2:]), contextlib.redirect_stderr(io.StringIO()) as err:
            with self.assertRaises(SystemExit) as raised:
                M["main"]()
            self.assertEqual(raised.exception.code, 2)
            self.assertIn("--expected-child-index", err.getvalue())
            self.assertFalse(report.exists())
        with patch.object(sys, "argv", argv), contextlib.redirect_stdout(io.StringIO()) as out:
            original = c.paths["log"].read_bytes()
            c.paths["log"].write_bytes(b"bad log")
            self.assertEqual(M["main"](), 2)
            self.assertFalse(report.exists())
            c.paths["log"].write_bytes(original)
            self.assertEqual(M["main"](), 0)
            self.assertEqual(json.loads(report.read_text(), parse_constant=self.fail), c.check())
            self.assertIn("PASS active A2", out.getvalue())


if __name__ == "__main__":
    unittest.main()
