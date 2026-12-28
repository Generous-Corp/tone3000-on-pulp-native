#!/usr/bin/env python3
"""Guards of the benchmark-ab.py commands."""
import importlib.util
import sys
import subprocess
import json
import struct
import unittest
from pathlib import Path
from unittest.mock import patch

HERE = Path(__file__).resolve().parent


def load(name: str, file: str):
    spec = importlib.util.spec_from_file_location(name, HERE / file)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


BENCH = load("benchmark", "benchmark-ab.py")
# Recorded renderer output and file builders, shared with the checks' tests.
SHARED = load("shared", "test-benchmark-checks.py")
PACED_LOG = SHARED.PACED_LOG
Scratch = SHARED.Scratch
threads = SHARED.threads
tone = SHARED.tone
wav = SHARED.wav


class CommandLineTest(unittest.TestCase):
    def test_the_script_runs_as_a_command(self):
        result = subprocess.run([sys.executable, "-B", str(HERE / "benchmark-ab.py")],
                                capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 2)
        self.assertIn("usage:", result.stderr)

    def test_there_is_no_way_to_record_an_existing_build(self):
        with patch.object(BENCH.sys, "stderr"), self.assertRaises(SystemExit):
            BENCH.parser().parse_args(["record", "--build-dir", "b", "--bundle", "x",
                                       "--output", "o"])

    def test_integer_lists_reject_duplicate_values(self):
        self.assertEqual(BENCH.integers("128,64"), (128, 64))
        for text in ("128,128", "1,1"):
            with self.subTest(text=text), self.assertRaisesRegex(
                    BENCH.argparse.ArgumentTypeError, "unique"):
                BENCH.integers(text)


class CommandTest(unittest.TestCase):
    def command(self, source, **options):
        return BENCH.build_command(Path("host"), Path(source), Path("in.wav"), Path("stem"),
                                   block=128, instances=1, **options)

    def test_both_plugins_are_paced_the_same_way(self):
        upstream = self.command("u.state", bundle=Path("u.vst3"), state=True)
        port = self.command("p.tonepreset", bundle=Path("p.vst3"))
        self.assertEqual(upstream[upstream.index("--block"):upstream.index("--vst3")],
                         port[port.index("--block"):port.index("--vst3")])
        for flag in ("--pace", "--settle-ms", "--preroll", "--metrics", "--thread-report"):
            self.assertEqual(flag in upstream, flag in port)
            self.assertIn(flag, port)
        self.assertIn("--state", upstream)
        self.assertNotIn("--state", port)

    def test_a_model_rig_switches_the_noise_gate_off(self):
        self.assertIn("--gate", self.command("a1.nam", bundle=Path("p.vst3")))
        self.assertIn("--gate", self.command("a1.nam"))
        for command in (self.command("p.tonepreset", bundle=Path("p.vst3")),
                        self.command("u.state", bundle=Path("u.vst3"), state=True)):
            self.assertNotIn("--gate", command)

    def test_a_preset_never_gets_rig_overrides(self):
        for options in ({"gpu": True}, {"cabinet": Path("c.wav")}):
            with self.subTest(options=options), self.assertRaisesRegex(BENCH.Refused, "preset"):
                self.command("p.tonepreset", bundle=Path("p.vst3"), **options)

    def test_the_probe_renders_without_a_bundle(self):
        probe = self.command("a1.nam", cabinet=Path("c.wav"), gpu=True)
        self.assertNotIn("--vst3", probe)
        self.assertIn("--shadow-report", probe)

    def test_children_get_an_empty_home_and_trace_only_when_asked(self):
        with patch.dict(BENCH.os.environ, {"PULP_TRACE_PATH": "leak"}):
            self.assertNotIn("PULP_TRACE_PATH", BENCH.child_environment(Path("h")))
            traced = BENCH.child_environment(Path("h"), Path("t.pftrace"))
        self.assertTrue(traced["PULP_TRACE_PATH"].endswith("t.pftrace"))
        self.assertTrue(traced["CFFIXED_USER_HOME"].endswith("h"))


class RunTest(Scratch):
    """`run` with a stand-in renderer, to prove the cross-cell refusals."""

    def arguments(self):
        files = {}
        for name in ("host", "model", "cabinet", "upstream_state", "upstream_a1_state", "port_preset"):
            files[name] = self.root / name
            files[name].write_bytes(name.encode())
        files["input"] = wav(self.root / "in.wav", tone(count=1024))
        return BENCH.argparse.Namespace(
            upstream=self.bundle("u.vst3"), port=self.bundle("p.vst3"), upstream_build_info=None,
            port_build_info=None, output=self.root / "out", rounds=1, blocks=(128,),
            instances=(1,), smoke=True, timeout=5, **files)

    def run_with(self, gain, latency, sustained=True, slots_match=True):
        def render(args, stem, command, input_frames, block, instances):
            name = stem.name
            count = len(input_frames) - latency(name)
            frames = [(0.0, 0.0)] * latency(name) + tone(gain(name), count)
            return ({"latency": latency(name), "wav_sha256": "0", "callback_median_us": 1.0,
                     "sustained": sustained, "slots_match": slots_match,
                     "callback_p99_us": 1.0, "callback_worst_us": 1.0, "p99_budget_share": 1.0,
                     "overruns": 0, "deadline_misses": 0, "process_cpu_ms": 1.0, "rss_mib": 1.0,
                     "plugin_load_ms": 1.0}, frames)
        arguments = self.arguments()
        with patch.object(BENCH, "release_record", return_value={}), \
                patch.object(BENCH, "is_traced", return_value=False), \
                patch.object(BENCH, "a1_cabinet_settings", return_value="1,0.5,0.5,1.0"), \
                patch.object(BENCH, "render", side_effect=render), \
                patch.object(BENCH, "execute", return_value=""), \
                patch.object(BENCH, "parse_delivery", return_value={"delivered": 1}):
            BENCH.run(arguments)
        return arguments.output

    @staticmethod
    def rig(name):
        return 0.5 if "-match-" in name else 0.25

    @staticmethod
    def gpu_latency(name):
        return 384 if name.endswith("port-gpu") else 0

    def test_a_fair_run_is_labelled_smoke(self):
        output = self.run_with(self.rig, self.gpu_latency)
        summary = json.loads((output / "summary.json").read_text())
        self.assertEqual(summary["status"], "smoke-not-a-result")
        self.assertEqual({row["build"] for row in summary["cells"]},
                         {"upstream", "upstream-a1", "port", "port-cpu", "port-gpu"})
        self.assertTrue((output / "summary.tsv").read_text().splitlines()[1].startswith("smoke-not-a-result"))
        self.assertEqual(len((output / "cells.jsonl").read_text().splitlines()), len(summary["cells"]))

    def test_gpu_delivery_probe_uses_the_active_block_size(self):
        arguments = self.arguments()
        arguments.blocks = (64,)
        quanta = []

        def delivery(log, instances, count):
            quanta.append(count)
            return {"delivered": 1}

        def render(args, stem, command, input_frames, block, instances):
            name = stem.name
            count = len(input_frames) - self.gpu_latency(name)
            gain = self.rig(name)
            frames = [(0.0, 0.0)] * self.gpu_latency(name) + [(gain, gain)] * count
            return ({"latency": self.gpu_latency(name), "wav_sha256": "0", "callback_median_us": 1.0,
                     "sustained": True, "slots_match": True, "callback_p99_us": 1.0,
                     "callback_worst_us": 1.0, "p99_budget_share": 1.0, "overruns": 0,
                     "deadline_misses": 0, "process_cpu_ms": 1.0, "rss_mib": 1.0,
                     "plugin_load_ms": 1.0}, frames)

        with patch.object(BENCH, "release_record", return_value={}), \
                patch.object(BENCH, "is_traced", return_value=False), \
                patch.object(BENCH, "a1_cabinet_settings", return_value="1,0.5,0.5,1.0"), \
                patch.object(BENCH, "render", side_effect=render), \
                patch.object(BENCH, "execute", return_value=""), \
                patch.object(BENCH, "parse_delivery", side_effect=delivery):
            BENCH.run(arguments)

        expected = (1024 + BENCH.TAIL_FRAMES + 64 - 1) // 64
        self.assertEqual(quanta, [expected])

    def test_an_overloaded_gpu_cell_is_recorded_not_compared(self):
        output = self.run_with(lambda name: 0.3 if name.endswith("port-gpu") else self.rig(name),
                               self.gpu_latency, sustained=False)
        summary = json.loads((output / "summary.json").read_text())
        self.assertFalse(all(match["compared"] for match in summary["audio_matches"]))
        self.assertIn("gpu/port-gpu/b128/i1", summary["not_sustained"])

    def test_overload_does_not_excuse_two_different_cpu_rigs(self):
        with self.assertRaisesRegex(BENCH.Refused, "do not match"):
            self.run_with(lambda name: 0.4 if name.endswith("-upstream") else self.rig(name),
                          self.gpu_latency, sustained=False)

    def assert_refused_without_summary(self, reason, gain, latency):
        with self.assertRaisesRegex(BENCH.Refused, reason):
            self.run_with(gain, latency)
        self.assertFalse((self.root / "out/summary.json").exists())

    def test_refuses_rigs_that_differ(self):
        self.assert_refused_without_summary(
            "do not match", lambda name: 0.4 if name.endswith("-upstream") else self.rig(name),
            self.gpu_latency)

    def test_refuses_a_factory_cell_that_used_the_gpu(self):
        self.assert_refused_without_summary(
            "CPU alone", self.rig,
            lambda name: 384 if name.endswith(("-port", "port-gpu")) else 0)

    def test_refuses_instances_that_differ(self):
        with self.assertRaisesRegex(BENCH.Refused, "instance's audio differs"):
            self.run_with(self.rig, self.gpu_latency, slots_match=False)

    def test_refuses_a_gpu_cell_that_ran_on_the_cpu(self):
        self.assert_refused_without_summary("ran on the CPU", self.rig, lambda name: 0)

    def test_refuses_a_gpu_cell_that_differs_while_keeping_up(self):
        self.assert_refused_without_summary(
            "do not match", lambda name: 0.3 if name.endswith("port-gpu") else self.rig(name),
            self.gpu_latency)

    def test_refuses_a_traced_bundle_in_a_timed_run(self):
        arguments = self.arguments()
        with patch.object(BENCH, "release_record", return_value={}), \
                patch.object(BENCH, "is_traced", return_value=True), \
                self.assertRaisesRegex(BENCH.Refused, "tracing compiled in"):
            BENCH.run(arguments)

    def test_refuses_a_matcher_that_cannot_tell_rigs_apart(self):
        self.assert_refused_without_summary("proves nothing", lambda name: 0.5, self.gpu_latency)


class RefusalTest(Scratch):
    def rendered(self, **changes):
        """render() over the files a renderer leaves, with one of them changed."""
        stem = self.root / "cell"
        source = tone(count=256)
        files = {".ns": "1\n1\n", ".json": {"plugin_instance_count": 1, "render_process_cpu_us": 1,
                                             "postrender_rss_bytes": 1, "plugin_load_us": 1},
                 ".threads.json": threads()}
        files.update(changes)
        for suffix, value in files.items():
            if value is not None:
                Path(f"{stem}{suffix}").write_text(value if isinstance(value, str) else json.dumps(value))
        wav(Path(f"{stem}.wav"), tone(0.5, 256))
        args = BENCH.argparse.Namespace(output=self.root, timeout=5)
        with patch.object(BENCH, "execute", return_value=PACED_LOG.replace("=384", "=0")):
            return BENCH.render(args, stem, [], source, 128, 1)[0]

    def test_a_complete_cell(self):
        self.assertEqual(self.rendered()["callback_median_us"], 0.001)

    def test_refuses_incomplete_cells(self):
        for reason, changes in (("timings are incomplete", {".ns": "1\n"}),
                                ("wrong instance count", {".json": {"plugin_instance_count": 2}})):
            with self.subTest(reason=reason), self.assertRaisesRegex(BENCH.Refused, reason):
                self.rendered(**changes)

    def test_refuses_a_missing_renderer_report(self):
        with self.assertRaisesRegex(BENCH.Refused, "missing renderer report"):
            self.rendered(**{".threads.json": None})

    def test_a_failed_renderer_is_refused(self):
        with self.assertRaisesRegex(BENCH.Refused, "renderer failed"):
            BENCH.execute([BENCH.sys.executable, "-c", "raise SystemExit(1)"], self.root / "f",
                          dict(BENCH.os.environ), 30)

    def test_run_needs_its_files_a_48k_input_and_a_round(self):
        arguments = RunTest.arguments(self)
        arguments.model = self.root / "absent"
        with self.assertRaisesRegex(BENCH.Refused, "missing input file"):
            BENCH.run(arguments)
        arguments.model = self.root / "cabinet"
        slow = bytearray(arguments.input.read_bytes())
        struct.pack_into("<I", slow, 24, 44100)
        arguments.input.write_bytes(slow)
        with patch.object(BENCH, "release_record", return_value={}), \
                patch.object(BENCH, "a1_cabinet_settings", return_value="1,0.5,0.5,1.0"), \
                self.assertRaisesRegex(BENCH.Refused, "48 kHz"):
            BENCH.run(arguments)
        with patch.object(BENCH, "run", return_value=0):
            argv = ["run", "--smoke", "--rounds", "0"]
            for name in ("host", "port", "port-build-info", "input", "model", "cabinet", "output",
                         "upstream", "upstream-build-info", "upstream-state", "upstream-a1-state", "port-preset"):
                argv += [f"--{name}", "x"]
            self.assertEqual(BENCH.main(argv), 1)

    def test_a_shipping_bundle_cannot_be_traced(self):
        arguments = RunTest.arguments(self)
        with patch.object(BENCH, "release_record", return_value={}), \
                self.assertRaisesRegex(BENCH.Refused, "has no tracing"):
            BENCH.trace(arguments)

    def test_a_trace_with_no_query_is_refused(self):
        arguments = RunTest.arguments(self)
        empty = self.root / "empty.sql"
        empty.write_text("-- nothing\n")
        with patch.object(BENCH, "release_record", return_value={}), \
                patch.object(BENCH, "is_traced", return_value=True), \
                patch.object(BENCH, "SQL_PATH", empty), \
                self.assertRaisesRegex(BENCH.Refused, "no query"):
            BENCH.trace(arguments)

    def test_a_bundle_that_writes_no_trace_is_refused(self):
        arguments = RunTest.arguments(self)
        arguments.block, arguments.trace_processor = 128, self.root / "tp"

        def execute(command, stem, environment, timeout):
            wav(Path(f"{stem}.wav"), tone(0.5, 1024))
            return PACED_LOG.replace("=384", "=0")

        with patch.object(BENCH, "release_record", return_value={}), \
                patch.object(BENCH, "is_traced", return_value=True), \
                patch.object(BENCH, "execute", side_effect=execute), \
                self.assertRaisesRegex(BENCH.Refused, "wrote no trace"):
            BENCH.trace(arguments)


class TraceTest(unittest.TestCase):
    def test_every_query_must_return_a_row(self):
        with self.assertRaisesRegex(BENCH.Refused, "no rows"):
            BENCH.require_rows("SELECT name FROM slice", '"name"\n')
        self.assertEqual(BENCH.require_rows("SELECT 1", '"name"\n"a"\n'), 1)

    def test_recorded_trace_processor_output_is_counted(self):
        # Both outputs are copied from trace_processor over one traced render,
        # with timing values replaced by 1. No match prints the header alone.
        found = ('"name","blocks","mean_us","worst_us"\n'
                 '"tone3000_nam_cpu_shadow",1846,1.000000,1.000000\n')
        self.assertEqual(BENCH.require_rows("SELECT name FROM slice", found), 1)
        with self.assertRaisesRegex(BENCH.Refused, "no rows"):
            BENCH.require_rows("SELECT name FROM slice", '"name","blocks"\n')

    def test_every_shipped_query_groups_or_lists_rows(self):
        # An aggregate without GROUP BY returns one row over no data at all.
        for query in BENCH.sql_queries(BENCH.SQL_PATH.read_text()):
            if any(word in query for word in ("COUNT(", "SUM(", "AVG(", "MAX(")):
                self.assertIn("GROUP BY", query)

    def test_queries_are_split_without_comments(self):
        self.assertEqual(BENCH.sql_queries("-- a; b\nSELECT 1;\n\nSELECT 2;\n"),
                         ["SELECT 1", "SELECT 2"])


if __name__ == "__main__":
    unittest.main()
