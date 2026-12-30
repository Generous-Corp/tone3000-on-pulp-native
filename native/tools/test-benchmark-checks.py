#!/usr/bin/env python3
"""Guards of benchmark_checks.py.

Renderer logs, thread reports and the WAV header were recorded from
tone3000-render-model; timing values in them are replaced by 1.
"""
import json
import re
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import benchmark_checks as BENCH


PACED_LOG = """host_latency_samples=384
scheduled_deadline_misses=0 max_callback_start_delay_ns=1 max_completion_lateness_ns=1
callback_overruns=0
"""

PROBE_HEAD = """scheduled_deadline_misses=0 max_callback_start_delay_ns=1 max_completion_lateness_ns=1
callback_overruns=0
host_rate=48000 total_latency_samples=384 gpu_stages=1 reference_chain_delay=0
gpu_blocks=748 fallback_blocks=0 completed_blocks=749 recovery_reason=0 added_latency_samples=384
"""

SHADOW = ("shadow index={index} stage=0 mode=worker inline_cost_total_pct=1 delivered=0 late=0 "
          "double_miss=0 input_dropped=0 resyncs=0 worker_interactive_qos=1 "
          "render_thread_qos=user_interactive\n")

PROBE_ONE = PROBE_HEAD + SHADOW.format(index=0)

PROBE_TWO = (PROBE_HEAD + SHADOW.format(index=0) + SHADOW.format(index=1)
             + "instance_gpu index=0 stages=1 blocks=748 fallback=0\n"
             + "instance_gpu index=1 stages=1 blocks=748 fallback=0\n"
             + "instances=2 gpu_instances=2 total_gpu_blocks=1496 total_fallback_blocks=0 "
               "callback_overruns=0\n")

# The first 44 bytes of a rendered WAV of 96,000 stereo float32 frames.
WAV_HEADER = bytes.fromhex("5249464624b80b0057415645666d7420100000000300020080bb000000dc"
                           "0500080020006461746100b80b00")

def threads(**render):
    """A report of the original plug-in's threads, as the renderer wrote it, cut to four."""
    main = {"name": "", "render": True, "qos": "user_interactive", "priority": 31, "realtime": False}
    main.update(render)
    return {"darwin_background": 0, "nice": 0, "threads": [
        main,
        {"name": "Pool", "render": False, "qos": "default", "priority": 31, "realtime": False},
        {"name": "Preset Stage", "render": False, "qos": "utility", "priority": 20, "realtime": False},
        {"name": "TONE3000 DSP Worker 1", "render": False, "qos": "unspecified", "priority": 97,
         "realtime": True}]}

def wav(path, frames):
    data = b"".join(struct.pack("<ff", left, right) for left, right in frames)
    header = bytearray(WAV_HEADER)
    struct.pack_into("<I", header, 4, 36 + len(data))
    struct.pack_into("<I", header, 40, len(data))
    path.write_bytes(bytes(header) + data)
    return path

def tone(scale=0.25, count=512):
    return [(scale * ((n % 7) - 3) / 3,) * 2 for n in range(count)]

def number(value):
    body = value.to_bytes((value.bit_length() + 7) // 8, "little")
    return bytes([len(body)]) + body

def variant(value):
    if isinstance(value, bool):
        payload = bytes([2 if value else 3])
    elif isinstance(value, bytes):
        payload = b"\x08" + value
    elif isinstance(value, float):
        payload = b"\x04" + struct.pack("<d", value)
    else:
        payload = b"\x05" + value.encode() + b"\0"
    return number(len(payload)) + payload

def node(kind, properties=None, children=()):
    """A node of the original's component state, in its stream format."""
    data = kind.encode() + b"\0" + number(len(properties or {}))
    for name, value in (properties or {}).items():
        data += name.encode() + b"\0" + variant(value)
    return data + number(len(children)) + b"".join(children)

def component_state(model=b"factory-model", ir=b"cabinet", second=True, nam_gain=0.5,
                    parameters=None):
    def block(identifier, kind, asset, enabled=True, output=0.5):
        properties = {"id": identifier, "type": kind, "enabled": enabled, "normalize": True,
                      "inputGain": nam_gain if kind == "nam" else 0.5, "outputGain": output, "mix": 1.0}
        cache = node("ModelCache", children=[node("CachedModel", {"data": asset})])
        return node("ChainBlock", properties, [cache])
    blocks = [block("one", "nam", model)]
    if second:
        blocks.append(block("two", "nam", b"second-model"))
    blocks.append(block("three", "ir", ir, output=0.625))
    values = {**BENCH.A1_GLOBALS, **(parameters or {})}
    params = [node("Param", {"id": name, "value": value}) for name, value in values.items()]
    return b"T3KB" + node("TONE3000State", children=[
        node("PARAMETERS", children=params), node("ChainBlocks", children=blocks)])

class Scratch(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)

    def bundle(self, name="x.vst3"):
        bundle = self.root / name
        (bundle / "Contents/MacOS").mkdir(parents=True)
        (bundle / "Contents/MacOS/x").write_bytes(b"binary")
        (bundle / "Contents/Info.plist").write_text(
            '<?xml version="1.0"?><plist version="1.0"><dict><key>CFBundleExecutable</key>'
            "<string>x</string></dict></plist>")
        return bundle


class A1StateTest(Scratch):
    def files(self):
        model, cabinet = self.root / "a1.nam", self.root / "cab.wav"
        model.write_bytes(b"a1-model-with-another-length" * 20)
        cabinet.write_bytes(b"cabinet")
        return model, cabinet

    def test_swaps_the_model_and_switches_the_other_off(self):
        model, cabinet = self.files()
        state = BENCH.a1_state(component_state(), model.read_bytes())
        first, second, ir = BENCH.chain_blocks(state)
        self.assertEqual(BENCH.cached_model(first), model.read_bytes())
        self.assertEqual((first["properties"]["enabled"], second["properties"]["enabled"]), (True, False))
        self.assertEqual(BENCH.a1_cabinet_settings(state, model, cabinet), "1,0.5,0.625,1.0")

    def test_refuses_a_state_where_the_other_model_stays_on(self):
        # The second block names itself after its "enabled" property, so the
        # swap switches the IR off and leaves that NAM block on.
        def block(properties, asset):
            cache = node("ModelCache", children=[node("CachedModel", {"data": asset})])
            return node("ChainBlock", properties, [cache])
        blocks = [block({"id": "one", "type": "nam", "enabled": True}, b"factory-model"),
                  block({"type": "nam", "enabled": True, "id": "two"}, b"second-model"),
                  block({"id": "three", "type": "ir", "enabled": True}, b"cabinet")]
        state = b"T3KB" + node("TONE3000State", children=[node("ChainBlocks", children=blocks)])
        with self.assertRaisesRegex(BENCH.Refused, "could not switch"):
            BENCH.a1_state(state, b"a1-model-with-another-length")

    def test_refuses_states_it_cannot_match(self):
        model, cabinet = self.files()
        good = BENCH.a1_state(component_state(), model.read_bytes())
        cases = (("not a component state", lambda: BENCH.chain_blocks(b"none")),
                 ("no NAM block", lambda: BENCH.a1_state(b"T3KB" + node("TONE3000State"), b"x")),
                 ("no embedded model", lambda: BENCH.cached_model({"children": []})),
                 ("cannot locate", lambda: BENCH.a1_state(component_state(model=b"second-model"), b"x")),
                 ("one NAM block followed", lambda: BENCH.a1_cabinet_settings(
                     component_state(), model, cabinet)),
                 ("different model", lambda: BENCH.a1_cabinet_settings(
                     component_state(second=False), model, cabinet)),
                 ("port's defaults", lambda: BENCH.a1_cabinet_settings(component_state(
                     model=model.read_bytes(), second=False, nam_gain=0.75), model, cabinet)),
                 ("gateEnabled differs", lambda: BENCH.a1_cabinet_settings(component_state(
                     model=model.read_bytes(), second=False, parameters={"gateEnabled": 1.0}),
                     model, cabinet)))
        for reason, call in cases:
            with self.subTest(reason=reason), self.assertRaisesRegex(BENCH.Refused, reason):
                call()
        self.assertEqual(len(BENCH.chain_blocks(good)), 3)


class BuildRecordTest(Scratch):
    def record(self, bundle, **changes):
        value = {"build_type": "Release", "source_git_dirty": False, "source_git_sha": "a" * 40,
                 "archs": ["arm64"], "bundle_sha256": BENCH.bundle_sha256(bundle)}
        value.update(changes)
        value = {key: item for key, item in value.items() if item is not None}
        path = self.root / "build.json"
        path.write_text(json.dumps(value))
        return path

    def test_accepts_a_record_of_this_bundle(self):
        bundle = self.bundle()
        self.assertEqual(BENCH.release_record(self.record(bundle), bundle)["build_type"], "Release")

    def test_refuses_each_wrong_field(self):
        bundle = self.bundle()
        for change, reason in (({"build_type": "Debug"}, "not Release"),
                               ({"source_git_dirty": True}, "dirty"),
                               ({"source_git_dirty": None}, "dirty or its state is not recorded"),
                               ({"source_git_sha": None}, "no source commit"),
                               ({"archs": ["arm64", "x86_64"]}, "arm64-only"),
                               ({"bundle_sha256": "0" * 64}, "does not describe")):
            with self.subTest(change=change), self.assertRaisesRegex(BENCH.Refused, reason):
                BENCH.release_record(self.record(bundle, **change), bundle)

    def test_refuses_a_bundle_changed_after_recording(self):
        bundle = self.bundle()
        path = self.record(bundle)
        (bundle / "Contents/MacOS/x").write_bytes(b"rebuilt")
        with self.assertRaisesRegex(BENCH.Refused, "does not describe"):
            BENCH.release_record(path, bundle)


class BuildTest(Scratch):
    """`build` with a stand-in cmake, which writes a cache and a bundle."""

    def source(self):
        source = self.root / "source"
        source.mkdir()
        for command in (["init", "-q"], ["-c", "user.name=t", "-c", "user.email=t@t", "commit",
                                          "-q", "--allow-empty", "-m", "one"]):
            subprocess.run(["git", "-C", str(source), *command], check=True)
        return source

    def build(self, source, during_build=lambda: None, build_type="Release", bundle="x.vst3"):
        real = subprocess.run
        build_dir = self.root / "build"

        def run(command, **options):
            if command[0] == "cmake" and "-S" in command:
                build_dir.mkdir()
                (build_dir / "CMakeCache.txt").write_text(f"CMAKE_BUILD_TYPE:STRING={build_type}\n")
            elif command[0] == "cmake":
                self.bundle("build/x.vst3")
                during_build()
            elif command[0] == "lipo":
                return subprocess.CompletedProcess(command, 0, stdout="arm64\n")
            else:
                return real(command, **options)
            return subprocess.CompletedProcess(command, 0)

        with patch.object(BENCH.subprocess, "run", side_effect=run):
            return BENCH.build_record(source, build_dir, bundle, ["x"], [])

    def test_records_what_the_build_compiled(self):
        source = self.source()
        record = self.build(source)
        self.assertEqual((record["build_type"], record["source_git_sha"]),
                         ("Release", BENCH.git(source, "rev-parse", "HEAD")))
        self.assertEqual(record["bundle_sha256"], BENCH.bundle_sha256(self.root / "build/x.vst3"))

    def test_refuses_a_build_directory_it_did_not_create(self):
        source = self.source()
        (self.root / "build").mkdir()
        with self.assertRaisesRegex(BENCH.Refused, "fresh build directory"):
            self.build(source)

    def test_refuses_a_bundle_outside_the_build(self):
        with self.assertRaisesRegex(BENCH.Refused, "not inside the build"):
            self.build(self.source(), bundle="../elsewhere.vst3")

    def test_refuses_a_dirty_source(self):
        source = self.source()
        (source / "edit").write_text("x")
        with self.assertRaisesRegex(BENCH.Refused, "source is dirty"):
            self.build(source)

    def test_refuses_a_source_edited_during_the_build(self):
        source = self.source()
        with self.assertRaisesRegex(BENCH.Refused, "changed while"):
            self.build(source, during_build=lambda: (source / "edit").write_text("x"))


class AudioTest(Scratch):
    def test_reads_the_renderer_header(self):
        rate, frames = BENCH.read_wav(wav(self.root / "a.wav", tone(count=8)))
        self.assertEqual((rate, len(frames)), (48000, 8))

    def test_a_difference_at_the_start_of_the_signal_fails_the_match(self):
        # A noise gate left on in one rig differs only while it opens.
        row = {"latency": 0, "build": "port-cpu", "sustained": True}
        steady = [(0.25, 0.25)] * 64
        opening = [(0.20, 0.20)] + steady[1:]
        with self.assertRaisesRegex(BENCH.Refused, "do not match"):
            BENCH.compare((steady, row), (opening, row), "cell")

    def test_a_difference_in_the_last_input_frames_is_not_dropped(self):
        row = {"latency": 0, "build": "port-cpu", "sustained": True}
        late = dict(row, latency=4)
        steady = [(0.25, 0.25)] * 64
        # Delayed by four frames and cut at the same length, so the last four are gone.
        cut = [(0.0, 0.0)] * 4 + steady[:-4]
        with self.assertRaisesRegex(BENCH.Refused, "before the input does"):
            BENCH.compare((steady, row), (cut, late), "cell", 64)
        tail = [(0.0, 0.0)] * 8
        wrong_end = [(0.0, 0.0)] * 4 + steady[:-1] + [(0.2, 0.2)] + tail[4:]
        with self.assertRaisesRegex(BENCH.Refused, "do not match"):
            BENCH.compare((steady + tail, row), (wrong_end, late), "cell", 64)

    def test_only_an_overloaded_gpu_render_is_excused(self):
        steady, other = [(0.25, 0.25)] * 64, [(0.2, 0.2)] * 64
        cpu = {"latency": 0, "build": "port-cpu", "sustained": False}
        gpu = {"latency": 0, "build": "port-gpu", "sustained": True}
        with self.assertRaisesRegex(BENCH.Refused, "do not match"):
            BENCH.compare((steady, cpu), (other, gpu), "cell")
        excused = BENCH.compare((steady, cpu), (other, dict(gpu, sustained=False)), "cell")
        self.assertFalse(excused["compared"])

    def test_refuses_truncated_and_non_finite_audio(self):
        path = wav(self.root / "a.wav", tone(count=8))
        path.write_bytes(path.read_bytes()[:-4])
        with self.assertRaisesRegex(BENCH.Refused, "truncated"):
            BENCH.read_wav(path)
        with self.assertRaisesRegex(BENCH.Refused, "non-finite"):
            BENCH.read_wav(wav(self.root / "b.wav", [(float("nan"), 0.0)]))

    def test_refuses_silence_dry_passthrough_and_a_wrong_length(self):
        dry = tone()
        with self.assertRaisesRegex(BENCH.Refused, "silent"):
            BENCH.check_output(wav(self.root / "s.wav", [(0.0, 0.0)] * len(dry)), dry, 0)
        with self.assertRaisesRegex(BENCH.Refused, "dry input"):
            BENCH.check_output(wav(self.root / "d.wav", dry), dry, 0)
        delayed = [(0.0, 0.0)] * 4 + dry[:-4]
        with self.assertRaisesRegex(BENCH.Refused, "dry input"):
            BENCH.check_output(wav(self.root / "l.wav", delayed), dry, 4)
        with self.assertRaisesRegex(BENCH.Refused, "shape"):
            BENCH.check_output(wav(self.root / "w.wav", tone(0.5, 256)), dry, 0)
        BENCH.check_output(wav(self.root / "o.wav", tone(0.5)), dry, 0)

    def test_match_aligns_latency_and_refuses_a_small_difference(self):
        base = tone()
        delayed = [(0.0, 0.0)] * 384 + base
        BENCH.require_match(BENCH.residual(base, 0, delayed, 384), "aligned")
        with self.assertRaisesRegex(BENCH.Refused, "do not match"):
            BENCH.require_match(BENCH.residual(base, 0, delayed, 0), "unaligned")
        # One part in a thousand is about -72 dBFS here.
        louder = [(left * 1.001, right * 1.001) for left, right in base]
        with self.assertRaisesRegex(BENCH.Refused, "do not match"):
            BENCH.require_match(BENCH.residual(base, 0, louder, 0), "gain")


class ReceiptTest(unittest.TestCase):
    def test_every_vst3_instance_is_reported_and_runs_the_same_way(self):
        first = "vst3_slot index=1 latency_samples=384 max_difference=0\n"
        second = "vst3_slot index=2 latency_samples=384 max_difference=0.25\n"
        self.assertEqual(BENCH.parse_slots(first + second, 3, 384), 0.25)
        self.assertEqual(BENCH.parse_slots("", 1, 0), 0.0)
        with self.assertRaisesRegex(BENCH.Refused, "every VST3 instance"):
            BENCH.parse_slots(first, 3, 384)
        with self.assertRaisesRegex(BENCH.Refused, "different latencies"):
            BENCH.parse_slots(first + second.replace("=384", "=0"), 3, 384)

    def test_every_instance_accounts_for_its_own_blocks(self):
        short = re.sub(r"(instance_gpu index=1 stages=\d+ blocks=)\d+", r"\g<1>10", PROBE_TWO)
        short = short.replace("double_miss=0", "double_miss=1", 1)
        with self.assertRaisesRegex(BENCH.Refused, "every block"):
            BENCH.parse_delivery(short, 2, 750)
        twice = PROBE_TWO.replace("instance_gpu index=1", "instance_gpu index=0")
        with self.assertRaisesRegex(BENCH.Refused, "receipts for every instance"):
            BENCH.parse_delivery(twice, 2, 750)
        shadows = PROBE_TWO.replace("shadow index=1", "shadow index=0")
        with self.assertRaisesRegex(BENCH.Refused, "receipts for every instance"):
            BENCH.parse_delivery(shadows, 2, 750)

    def test_paced_log_needs_every_line(self):
        self.assertEqual(BENCH.parse_paced_log(PACED_LOG)["latency"], 384)
        for line in PACED_LOG.splitlines(keepends=True):
            with self.subTest(line=line), self.assertRaisesRegex(BENCH.Refused, "expected one"):
                BENCH.parse_paced_log(PACED_LOG.replace(line, ""))

    def test_reads_recorded_delivery_receipts(self):
        self.assertEqual(BENCH.parse_delivery(PROBE_ONE, 1, 750),
                         {"delivered": 748, "fallback": 0, "double_miss": 0})
        self.assertEqual(BENCH.parse_delivery(PROBE_TWO, 2, 750)["delivered"], 1496)
        dropped = PROBE_ONE.replace("double_miss=0", "double_miss=3").replace("gpu_blocks=748",
                                                                            "gpu_blocks=744")
        self.assertEqual(BENCH.parse_delivery(dropped, 1, 750)["double_miss"], 3)

    def test_accepts_only_a_started_transport_worker(self):
        def report(qos, worker):
            return PROBE_ONE.replace("worker_interactive_qos=1", f"worker_interactive_qos={qos} transport_worker={worker}")
        for qos, worker in ((0, "realtime"), (1, "sdk_fallback")):
            self.assertEqual(BENCH.parse_delivery(report(qos, worker), 1, 750)["delivered"], 748)
        for qos, worker in ((1, "realtime"), ("unavailable", "realtime"), (0, "sdk_fallback"), (0, "none"),
                            (0, "unavailable"), (0, "Realtime")):
            with self.subTest(qos=qos, worker=worker), self.assertRaisesRegex(BENCH.Refused, "time constraint"):
                BENCH.parse_delivery(report(qos, worker), 1, 750)

    def test_refuses_each_bad_delivery_receipt(self):
        cases = {
            "no delivery receipt": PROBE_ONE.replace("gpu_blocks=748 ", "gpu_blocks= "),
            "receipts for every instance": PROBE_ONE.split("shadow")[0],
            "recovered": PROBE_ONE.replace("recovery_reason=0", "recovery_reason=2"),
            "wrong latency": PROBE_ONE.replace("added_latency_samples=384", "added_latency_samples=0"),
            "did not get interactive": PROBE_ONE.replace("worker_interactive_qos=1",
                                                         "worker_interactive_qos=0"),
            "lowered or unknown": PROBE_ONE.replace("render_thread_qos=user_interactive",
                                                    "render_thread_qos=utility"),
            "double-miss": PROBE_ONE.replace("double_miss=0 ", ""),
            "lacks a double-miss": PROBE_ONE.replace("double_miss=0", "double_miss=-1"),
            "delivered no blocks": PROBE_ONE.replace("gpu_blocks=748", "gpu_blocks=0"),
            "every block": PROBE_ONE.replace("gpu_blocks=748", "gpu_blocks=10"),
            "on the CPU": PROBE_ONE + "GPU NAM stages=1 CPU NAM stages=1: shape\n",
        }
        for reason, log in cases.items():
            with self.subTest(reason=reason), self.assertRaisesRegex(BENCH.Refused, reason):
                BENCH.parse_delivery(log, 1, 750)

    def test_refuses_lowered_threads_and_lists_helpers(self):
        summary = BENCH.check_threads(threads())
        self.assertEqual(summary["lowered"], ["Preset Stage"])
        self.assertEqual(summary["realtime"], 1)
        for change in ({"qos": "background"}, {"qos": "utility"}, {"priority": 20}, {"priority": None}):
            with self.subTest(change=change), self.assertRaisesRegex(BENCH.Refused, "audio thread"):
                BENCH.check_threads(threads(**change))
        for key in ("darwin_background", "nice"):
            report = threads()
            report[key] = 1
            with self.subTest(key=key), self.assertRaisesRegex(BENCH.Refused, "process priority"):
                BENCH.check_threads(report)
        with self.assertRaisesRegex(BENCH.Refused, "no threads"):
            BENCH.check_threads({"darwin_background": 0, "nice": 0, "threads": []})
        report = threads()
        report["threads"][1]["priority"] = -1
        with self.assertRaisesRegex(BENCH.Refused, "readable priority"):
            BENCH.check_threads(report)
        report = threads(render=False)
        with self.assertRaisesRegex(BENCH.Refused, "did not identify"):
            BENCH.check_threads(report)

    def test_missing_or_zero_metrics_are_errors(self):
        for metrics in ({}, {"plugin_load_us": 0}, {"plugin_load_us": True}):
            with self.subTest(metrics=metrics), self.assertRaisesRegex(BENCH.Refused, "metric"):
                BENCH.metric(metrics, "plugin_load_us")


class BundleIdentityTest(Scratch):
    def plist(self, bundle, name):
        (bundle / "Contents/Info.plist").write_text(
            '<plist version="1.0"><dict><key>CFBundleExecutable</key>'
            f"<string>{name}</string></dict></plist>")

    def move_out(self, bundle, relative):
        """Move a part of the bundle outside it and leave a link in its place."""
        outside = self.root / f"outside-{bundle.name}"
        (bundle / relative).rename(outside)
        (bundle / relative).symlink_to(outside)

    def test_the_executable_is_one_file_name(self):
        (self.root / "other").write_bytes(b"other binary")
        for index, name in enumerate((str(self.root / "other"), "../../../other", "..", "sub/x")):
            with self.subTest(name=name):
                bundle = self.bundle(f"{index}.vst3")
                (bundle / "Contents/MacOS/sub").mkdir()
                (bundle / "Contents/MacOS/sub/x").write_bytes(b"other binary")
                self.plist(bundle, name)
                with self.assertRaisesRegex(BENCH.Refused, "not a file name"):
                    BENCH.plugin_executable(bundle)

    def test_no_part_on_the_way_to_the_executable_is_a_link(self):
        for index, part in enumerate(("Contents", "Contents/Info.plist", "Contents/MacOS",
                                      "Contents/MacOS/x")):
            with self.subTest(part=part):
                bundle = self.bundle(f"{index}.vst3")
                self.move_out(bundle, part)
                with self.assertRaisesRegex(BENCH.Refused, "is a symlink"):
                    BENCH.plugin_executable(bundle)

    def test_a_record_does_not_cover_what_a_link_leads_to(self):
        bundle = self.bundle()
        record = self.root / "record.json"
        record.write_text(json.dumps({
            "build_type": "Release", "source_git_dirty": False, "source_git_sha": "0" * 40,
            "archs": ["arm64"], "bundle_sha256": BENCH.bundle_sha256(bundle)}))
        (bundle / "Contents/MacOS/inside").symlink_to("x")
        BENCH.bundle_sha256(bundle)
        (bundle / "Contents/Resources").symlink_to(self.root)
        with self.assertRaisesRegex(BENCH.Refused, "links outside"):
            BENCH.bundle_sha256(bundle)
        (bundle / "Contents/Resources").unlink()
        (bundle / "Contents/MacOS/inside").unlink()
        self.move_out(bundle, "Contents/MacOS/x")
        with patch.object(BENCH, "bundle_sha256", return_value=json.loads(
                record.read_text())["bundle_sha256"]), \
                self.assertRaisesRegex(BENCH.Refused, "is a symlink"):
            BENCH.release_record(record, bundle)


class CountTest(unittest.TestCase):
    def test_refuses_a_run_with_nothing_to_account_for(self):
        for instances, quanta in ((0, 100), (-1, 100), (1, 0), (1, 3), (1, -1)):
            with self.subTest(instances=instances, quanta=quanta), \
                    self.assertRaisesRegex(BENCH.Refused, "no delivery to check"):
                BENCH.parse_delivery("", instances, quanta)
        for instances in (0, -1):
            with self.subTest(instances=instances), \
                    self.assertRaisesRegex(BENCH.Refused, "no instance to check"):
                BENCH.parse_slots("", instances, 0)

    def test_refuses_a_difference_that_is_not_a_peak_level(self):
        for value in ("nan", "inf", "-1", "x"):
            log = f"vst3_slot index=1 latency_samples=0 max_difference={value}\n"
            with self.subTest(value=value), self.assertRaisesRegex(BENCH.Refused, "difference"):
                BENCH.parse_slots(log, 2, 0)

    def test_refuses_negative_latencies_and_frame_counts(self):
        frames = tone()
        for latencies, required in (((-1, 0), 0), ((0, -1), 0), ((0, 0), -1)):
            with self.subTest(latencies=latencies, required=required), \
                    self.assertRaisesRegex(BENCH.Refused, "negative"):
                BENCH.residual(frames, latencies[0], frames, latencies[1], required)


class CheckRefusalTest(Scratch):
    def test_bundle_and_record_inputs(self):
        bundle = self.bundle()
        (bundle / "Contents/MacOS/x").unlink()
        with self.assertRaisesRegex(BENCH.Refused, "executable is missing"):
            BENCH.plugin_executable(bundle)
        (bundle / "Contents/Info.plist").write_text('<plist version="1.0"><dict/></plist>')
        with self.assertRaisesRegex(BENCH.Refused, "CFBundleExecutable"):
            BENCH.plugin_executable(bundle)
        (self.root / "bad.json").write_text("{")
        with self.assertRaisesRegex(BENCH.Refused, "invalid build record"):
            BENCH.release_record(self.root / "bad.json", bundle)

    def test_malformed_wav_files(self):
        path = self.root / "a.wav"
        path.write_bytes(b"OggS" + bytes(40))
        with self.assertRaisesRegex(BENCH.Refused, "not a WAV"):
            BENCH.read_wav(path)
        path.write_bytes(WAV_HEADER[:36])
        with self.assertRaisesRegex(BENCH.Refused, "lacks format or data"):
            BENCH.read_wav(path)
        mono = bytearray(wav(path, tone(count=8)).read_bytes())
        struct.pack_into("<H", mono, 22, 1)
        path.write_bytes(mono)
        with self.assertRaisesRegex(BENCH.Refused, "stereo float32"):
            BENCH.read_wav(path)
        with self.assertRaisesRegex(BENCH.Refused, "shorter than their latency"):
            BENCH.residual(tone(count=8), 8, tone(count=8), 0)

    def test_tracing_is_read_from_the_binary(self):
        bundle = self.bundle()
        self.assertFalse(BENCH.is_traced(bundle))
        (bundle / "Contents/MacOS/x").write_bytes(b"binary perfetto")
        self.assertTrue(BENCH.is_traced(bundle))


if __name__ == "__main__":
    unittest.main()
