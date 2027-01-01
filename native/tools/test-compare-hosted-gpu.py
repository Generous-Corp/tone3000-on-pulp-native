"""Synthetic telemetry regressions. These are not runtime qualification receipts."""
import hashlib
import json
import os
import runpy
import struct
import sys
import tempfile
import unittest
import wave
from pathlib import Path
from unittest.mock import patch

driver = runpy.run_path(str(Path(__file__).with_name("compare-hosted-gpu.py")))
matrix = driver["main"]
classify_workload = driver["classify_workload"]


class MatrixTest(unittest.TestCase):
    def exercise(self, change=lambda path, log: log, duplicate_lanes=False,
                 frames=500, corrupt_lane=None, elapsed_ns=12000, fewer=0,
                 first_delay_ns=1, final_delay_ns=1, extra_budget_ns=0,
                 mutate_after_validation=None, deadline_change=None, input_path=None, model_path=None,
                 captured_inputs=None, zero_callback=False, captured_environments=None,
                 metrics_change=None, captured_summary=None):
        def render(cmd, stdout, **kwargs):
            wav, timing = Path(cmd[3]), Path(cmd[4])
            if captured_environments is not None:
                environment = kwargs.get("env", os.environ)
                captured_environments.append(("PULP_TRACE_PATH" in environment, environment.get("T3K_TEST")))
            if captured_inputs is not None:
                captured_inputs.append((Path(cmd[1]).read_bytes(), Path(cmd[2]).read_bytes()))
            deadline = Path(cmd[cmd.index("--deadline-telemetry") + 1])
            gpu = int("--gpu" in cmd)
            count = int(cmd[cmd.index("--instances") + 1])
            block = int(cmd[cmd.index("--block") + 1])
            for lane in range(1, count + 1):
                lane_value = 0.125 if duplicate_lanes else 0.125 * lane
                samples = bytearray(frames * 8)
                aligned_last = frames - 384 - 1
                sample_frame = aligned_last + (384 if gpu else 0)
                right = lane_value + 0.25 if gpu and (count, lane) == corrupt_lane else lane_value
                struct.pack_into("<ff", samples, sample_frame * 8, lane_value, right)
                out = wav if lane == 1 else Path(f"{wav.with_suffix('')}-lane-{lane}.wav")
                out.write_bytes(struct.pack("<4sI8sIHHIIHH4sI", b"RIFF", len(samples) + 36,
                                            b"WAVEfmt ", 16, 3, 2, 48000, 384000, 8, 32,
                                            b"data", len(samples)) + samples)
            callback_count = (frames + block - 1) // block
            durations = [elapsed_ns] * callback_count
            if zero_callback:
                durations[1] = 0
            timing.write_text("".join(f"{elapsed}\n" for elapsed in durations))
            start_delays = [1] * callback_count
            start_delays[0] = first_delay_ns
            start_delays[-1] = final_delay_ns
            lines = []
            previous = 0
            for i, start_delay in enumerate(start_delays):
                end = int(min((i + 1) * block, frames) / 48000 * 1e9)
                budget = end - previous
                previous = end
                if i == callback_count - 1:
                    budget += extra_budget_ns
                elapsed = durations[i]
                lines.append(f"{elapsed} {start_delay} {budget} {budget - start_delay - elapsed}")
            text = "\n".join(lines) + "\n"
            deadline.write_text(deadline_change(text) if deadline_change else text)
            metrics_path = Path(cmd[cmd.index("--metrics") + 1])
            metrics = {
                "render_process_cpu_us": 1000 + count,
                "prerender_rss_bytes": 10_000 + count,
                "postrender_rss_bytes": 11_000 + count,
                "process_peak_rss_bytes": 12_000 + count,
            }
            if metrics_change:
                metrics_change(metrics)
            metrics_path.write_text(json.dumps(metrics))
            max_start_delay = max(start_delays)
            log = (f"scheduled_deadline_misses=0 max_callback_start_delay_ns={max_start_delay} max_completion_lateness_ns=0\n"
                   f"host_rate=48000 total_latency_samples={384 * gpu} gpu_stages={gpu} reference_chain_delay=0\n")
            log += "callback_overruns=0\n"
            blocks = gpu * (frames // 128 - 2 - fewer)
            if gpu:
                log += f"gpu_blocks={blocks} fallback_blocks=0 completed_blocks={blocks} recovery_reason=0 added_latency_samples=384\n"
            if count > 1:
                for i in range(count):
                    log += f"instance_gpu index={i} stages={gpu} blocks={blocks} fallback=0\n"
                log += (f"instances={count} gpu_instances={count * gpu} total_gpu_blocks={count * blocks} "
                    "total_fallback_blocks=0 callback_overruns=0\n")
            stdout.write(change(wav.name, log))

        with tempfile.TemporaryDirectory() as tmp, patch("subprocess.run", side_effect=render), \
                patch.dict(matrix.__globals__, validate_a1_model=lambda _: None,
                           validate_stereo_48k_input=(mutate_after_validation or (lambda _: frames))), \
                patch.object(sys, "argv", ["matrix", __file__, str(model_path or __file__),
                                           str(input_path or __file__), tmp]):
            try:
                matrix()
            except BaseException:
                if captured_summary is not None:
                    captured_summary.append((Path(tmp) / "summary.json").exists())
                raise
            return json.loads((Path(tmp) / "summary.json").read_text(), parse_constant=self.fail)

    def test_exact_residual_is_strict_json(self):
        summary = self.exercise()
        cells = summary["cells"]
        self.assertEqual(len(cells), 6)
        self.assertTrue(all(cell["peak_residual_dbfs"] is None for cell in cells))
        self.assertTrue(all(run["max_callback_start_delay_ns"] == 1 and
                            run["max_completion_lateness_ns"] == 0
                            for cell in cells for run in cell["runs"]))

    def test_process_cpu_and_rss_metrics_are_recorded_for_four_instance_runs(self):
        summary = self.exercise()
        runs = [run for cell in summary["cells"] if cell["instances"] == 4
                for run in cell["runs"]]
        self.assertEqual(len(runs), 12)
        for run in runs:
            self.assertGreaterEqual(run["render_process_cpu_us"], 1004)
            self.assertGreaterEqual(run["prerender_rss_bytes"], 10004)
            self.assertGreaterEqual(run["postrender_rss_bytes"], 11004)
            self.assertGreaterEqual(run["process_peak_rss_bytes"], 12004)

    def test_missing_process_metric_fails_closed(self):
        def remove_cpu(metrics):
            metrics.pop("render_process_cpu_us")

        with self.assertRaisesRegex(SystemExit, "missing or invalid process metrics"):
            self.exercise(metrics_change=remove_cpu)

    def test_invalid_process_metric_types_sign_and_zero_fail_closed(self):
        for value in (1.25, "1000", True, 0, -1):
            with self.subTest(value=repr(value)):
                def mutate(metrics, value=value):
                    metrics["render_process_cpu_us"] = value

                with self.assertRaisesRegex(SystemExit, "missing or invalid process metrics"):
                    self.exercise(metrics_change=mutate)

    def test_invalid_optional_gpu_execution_metric_fails_closed(self):
        for value in (0, 1.25, "1000", True, -1):
            with self.subTest(value=repr(value)):
                def mutate(metrics, value=value):
                    metrics["gpu_execution_time_us"] = value

                with self.assertRaisesRegex(SystemExit, "invalid GPU execution metric"):
                    self.exercise(metrics_change=mutate)

    def test_every_cell_has_an_explicit_workload_verdict_and_scope(self):
        summary = self.exercise()
        self.assertEqual(summary["schema_version"], 2)
        self.assertFalse(summary["evidence"]["realtime_claim"])
        self.assertFalse(summary["evidence"]["a2_claim"])
        self.assertEqual(summary["decision_counts"], {"GPU useful": 0,
                                                        "GPU not useful": 0,
                                                        "inconclusive": 6})
        for cell in summary["cells"]:
            verdict = cell["workload_verdict"]
            self.assertIn(verdict["decision"], {"GPU useful", "GPU not useful", "inconclusive"})
            self.assertEqual(verdict["model_sharing"], "unmeasured")
            self.assertIsNone(verdict["model_load_count"])
            self.assertIn("process_cpu_us", verdict["delta"])

    def test_verdict_requires_aggregate_cpu_win_for_positive_gpu_result(self):
        summary = self.exercise()
        cell = summary["cells"][0]
        for run in cell["runs"]:
            if run["mode"] == "cpu":
                run["render_process_cpu_us"] = 2000
                run["callback_p95_us"] = 800
            else:
                run["render_process_cpu_us"] = 1000
                run["callback_p95_us"] = 900
                run["gpu_execution_time_us"] = 100
        verdict = classify_workload(cell, 500)
        self.assertEqual(verdict["decision"], "GPU useful")
        self.assertIn("lower_aggregate_process_cpu", verdict["reasons"])

    def test_lower_callback_p95_with_higher_process_cpu_is_inconclusive(self):
        summary = self.exercise()
        cell = summary["cells"][0]
        for run in cell["runs"]:
            if run["mode"] == "cpu":
                run["render_process_cpu_us"] = 1000
                run["callback_p95_us"] = 900
            else:
                run["render_process_cpu_us"] = 2000
                run["callback_p95_us"] = 700
        verdict = classify_workload(cell, 500)
        self.assertEqual(verdict["decision"], "inconclusive")
        self.assertIn("lower_callback_p95_but_no_aggregate_process_cpu_win", verdict["reasons"])

    def test_gpu_failed_runtime_gate_is_explicitly_not_useful(self):
        summary = self.exercise()
        cell = summary["cells"][0]
        cell["runs"][1]["deadline_misses"] = 1
        verdict = classify_workload(cell, 500)
        self.assertEqual(verdict["decision"], "GPU not useful")
        self.assertIn("gpu_failed_realtime_gate_or_used_fallback", verdict["reasons"])

    def test_failed_matrix_is_fail_closed_without_a_summary(self):
        captured = []
        with self.assertRaisesRegex(SystemExit, "callback deadline gate failed"):
            self.exercise(lambda path, log: log.replace("callback_overruns=0", "callback_overruns=1")
                          if path == "1inst-32frames-cpu-1.wav" else log,
                          captured_summary=captured)
        self.assertEqual(captured, [False])

    def test_each_paced_trial_ignores_inherited_trace_path(self):
        environments = []
        with patch.dict(os.environ, {"PULP_TRACE_PATH": "diagnostic.pftrace", "T3K_TEST": "kept"}):
            self.exercise(captured_environments=environments)
            self.assertEqual(os.environ["PULP_TRACE_PATH"], "diagnostic.pftrace")
        self.assertEqual(environments, [(False, "kept")] * 24)

    def test_callback_overruns_are_exact_and_required_for_single_instances(self):
        changes = {
            "nonzero": lambda log: log.replace("callback_overruns=0", "callback_overruns=1"),
            "missing": lambda log: log.replace("callback_overruns=0\n", ""),
            "malformed": lambda log: log.replace("callback_overruns=0", "callback_overruns=bad"),
            "duplicate": lambda log: log + next(line for line in log.splitlines()
                                                   if "callback_overruns=" in line) + "\n",
        }
        for target in ("1inst-32frames-cpu-1.wav", "1inst-32frames-gpu-2.wav",
                       "1inst-32frames-gpu-3.wav", "1inst-32frames-cpu-4.wav"):
            for name, change in changes.items():
                with self.subTest(target=target, report=name), self.assertRaises(SystemExit):
                    self.exercise(lambda path, log, target=target, change=change:
                                  change(log) if path == target else log)

    def test_long_non_round_input_checks_last_aligned_sample_in_every_lane(self):
        frames = 48011
        summary = self.exercise(frames=frames)
        self.assertTrue(all(cell["residual_compared_frames"] == frames - 384
                            for cell in summary["cells"]))
        self.assertTrue(all(len(cell.get("extra_lanes", [])) == 3
                            for cell in summary["cells"] if cell["instances"] == 4))
        for instances, lane in ((1, 1), (4, 1), (4, 2), (4, 3), (4, 4)):
            location = (f"residual gate failed at {instances} instances, 32 frames" if lane == 1 else
                        f"lane residual gate failed at lane {lane}, 32 frames")
            with self.subTest(instances=instances, lane=lane), self.assertRaisesRegex(SystemExit, location):
                self.exercise(frames=frames, corrupt_lane=(instances, lane))

    def test_malformed_duplicate_timing_lines_fail(self):
        for line in ("scheduled_deadline_misses=1", "scheduled_deadline_misses =1",
                     "  scheduled_deadline_misses=1", "callback_overruns =1", " callback_overruns=1"):
            with self.subTest(line=line), self.assertRaisesRegex(SystemExit, "report"):
                self.exercise(lambda path, log: log + line + "\n" if path == "1inst-32frames-gpu-3.wav" else log)

    def test_duplicate_deadline_telemetry_cannot_qualify(self):
        def duplicate(text):
            return text + text.splitlines()[0] + "\n"

        with self.assertRaisesRegex(SystemExit, "invalid callback deadline telemetry"):
            self.exercise(deadline_change=duplicate)

    def test_impossible_start_delay_and_completions(self):
        for n in (1000000, 660000, 654667):
            with self.subTest(n=n), self.assertRaisesRegex(SystemExit, "completion reports disagree"):
                self.exercise(first_delay_ns=n)
        with self.assertRaises(SystemExit):
            self.exercise(lambda path, log: log.replace("completed_blocks=1", "completed_blocks=4")
                          if path == "1inst-32frames-gpu-3.wav" else log)
        # At 500 frames the adapter can submit at most three full quanta.
        self.exercise(lambda path, log: log.replace("completed_blocks=1", "completed_blocks=3"))

    def test_start_delay_is_charged_once_including_exact_deadline(self):
        # At 48 kHz the first 32-frame deadline is 666666 ns. The partial
        # 20-frame tail at 500 frames has a 416666 ns budget.
        self.exercise(first_delay_ns=330000)
        summary = self.exercise(first_delay_ns=654666, final_delay_ns=404666)
        self.assertEqual(summary["cells"][0]["runs"][0]["minimum_callback_slack_ns"], 0)
        with self.assertRaisesRegex(SystemExit, "completion reports disagree"):
            self.exercise(final_delay_ns=404667)

    def test_deadline_reports_must_agree_with_individual_finishes(self):
        def late(path, log):
            return log.replace("misses=0", "misses=1").replace("lateness_ns=0", "lateness_ns=1")

        with self.assertRaisesRegex(SystemExit, "completion reports disagree"):
            self.exercise(late)
        with self.assertRaisesRegex(SystemExit, "completion reports disagree"):
            self.exercise(late, first_delay_ns=654668)
        with self.assertRaisesRegex(SystemExit, "callback deadline gate failed"):
            self.exercise(late, first_delay_ns=654667)

    def test_late_partial_callback_is_checked_against_its_paired_slack(self):
        with self.assertRaisesRegex(SystemExit, "completion reports disagree"):
            self.exercise(final_delay_ns=600000)

    def test_inflated_partial_budget_cannot_hide_late_callback(self):
        with self.assertRaisesRegex(SystemExit, "deadline telemetry disagrees.*callback 15"):
            self.exercise(final_delay_ns=600000, extra_budget_ns=1000000)
        for delta in (-1, 1):
            with self.subTest(delta=delta), self.assertRaisesRegex(SystemExit, "deadline telemetry disagrees"):
                self.exercise(extra_budget_ns=delta)

    def test_truncated_absolute_deadline_on_partial_block(self):
        # C++ frameTime(96096) truncates to 2001999999 ns, one below integer division.
        summary = self.exercise(frames=96096)
        for cell in summary["cells"]:
            if cell["block_frames"] == 128:
                self.assertEqual(cell["runs"][0]["minimum_callback_slack_ns"], 1999999 - 1 - 12000)

    def test_one_zero_callback_fails_even_with_consistent_deadlines(self):
        with self.assertRaisesRegex(SystemExit, "invalid callback timing"):
            self.exercise(zero_callback=True)

    def test_gpu_recovery_fails_on_a_repeat_even_when_all_blocks_arrive(self):
        for instances in (1, 4):
            with self.subTest(instances=instances), self.assertRaisesRegex(SystemExit, "GPU delivery"):
                self.exercise(lambda path, log: log.replace("recovery_reason=0", "recovery_reason=1")
                              if path == f"{instances}inst-32frames-gpu-3.wav" else log)

    def test_malformed_deadline_metrics(self):
        with self.assertRaisesRegex(SystemExit, "invalid callback deadline telemetry"):
            self.exercise(final_delay_ns=-1)
        with self.assertRaisesRegex(SystemExit, "invalid callback deadline telemetry"):
            self.exercise(deadline_change=lambda text: text.replace("416666", "416666.0", 1))
        with self.assertRaisesRegex(SystemExit, "valid scheduled_deadline_misses reports"):
            self.exercise(lambda path, log: log.replace("delay_ns=1", "delay_ns=NaN"))

    def test_maximum_delay_must_match_callback_rows(self):
        self.exercise(first_delay_ns=100000)
        for reported in (1, 654667):
            with self.subTest(reported=reported), self.assertRaisesRegex(SystemExit, "maximum callback start delay"):
                self.exercise(lambda path, log: log.replace("delay_ns=100000", f"delay_ns={reported}"),
                              final_delay_ns=100000)

    def test_malformed_duplicate_delivery_and_latency_reports(self):
        for key in ("host_rate=", "instances=", "gpu_blocks=", "instance_gpu "):
            def duplicate(path, log):
                if path != "4inst-32frames-gpu-3.wav":
                    return log
                row = next(row for row in log.splitlines() if row.startswith(key))
                return log + row.replace("=0", "=1") + " \n"
            with self.subTest(key=key), self.assertRaises(SystemExit):
                self.exercise(duplicate)

    def test_input_pin_is_checked_before_rendering(self):
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "input.wav"
            with wave.open(str(source), "wb") as audio:
                audio.setparams((2, 2, 48000, 0, "NONE", ""))
                audio.writeframes(bytes(2000))
            pin = hashlib.sha256(source.read_bytes()).hexdigest()
            validator = matrix.__globals__["validate_stereo_48k_input"]
            with patch.dict(matrix.__globals__, EXPECTED_INPUT_SHA256=pin, validate_a1_model=lambda _: None):
                self.assertEqual(validator(source), 500)
                data = source.read_bytes()
                source.write_bytes(data[:-1] + b"\x01")
                with patch.object(sys, "argv", ["matrix", __file__, __file__, str(source), tmp]), \
                        patch("subprocess.run") as render, self.assertRaisesRegex(SystemExit, "pinned stereo"):
                    matrix()
                render.assert_not_called()

    def test_renderer_receives_private_snapshot_after_source_mutation(self):
        seen_inputs = []
        with tempfile.TemporaryDirectory() as tmp:
            model = Path(tmp) / "original.nam"
            model.write_bytes(b"original model")
            source = Path(tmp) / "input.wav"
            with wave.open(str(source), "wb") as audio:
                audio.setparams((2, 2, 48000, 0, "NONE", ""))
                audio.writeframes(bytes(2000))
            original = source.read_bytes()

            def mutate_after_snapshot(snapshot):
                self.assertNotEqual(snapshot, source)
                model.write_bytes(b"replacement model")
                source.write_bytes(original[:-1] + b"\x01")
                return 500

            self.exercise(input_path=source, model_path=model, captured_inputs=seen_inputs,
                          mutate_after_validation=mutate_after_snapshot)
        self.assertEqual(len(seen_inputs), 24)
        self.assertEqual(seen_inputs, [(b"original model", original)] * 24)

    def test_repeat_delivery_and_latency(self):
        for old, new in (("fallback_blocks=0", "fallback_blocks=1"), ("gpu_blocks=1", "gpu_blocks=0"),
                         ("completed_blocks=1", "completed_blocks=0"),
                         ("added_latency_samples=384", "added_latency_samples=0"), ("host_rate=48000", "host_rate=44100")):
            with self.subTest(replacement=new), self.assertRaises(SystemExit):
                self.exercise(lambda path, log: log.replace(old, new) if path == "1inst-32frames-gpu-3.wav" else log)

    def test_non_48000_frame_input_is_checked_end_to_end(self):
        original = matrix.__globals__["aligned_residual"]

        def require_frame_count(*args, **kwargs):
            self.assertEqual(kwargs.get("expected_frames"), 50000)
            return original(*args, **kwargs)

        with patch.dict(matrix.__globals__, aligned_residual=require_frame_count):
            summary = self.exercise(frames=50000)
        self.assertTrue(all(cell["residual_compared_frames"] == 50000 - 384
                            for cell in summary["cells"]))

    def test_single_instance_callback_overruns_are_required(self):
        with self.assertRaisesRegex(SystemExit, "callback deadline gate failed"):
            self.exercise(lambda path, log: log.replace("callback_overruns=0", "callback_overruns=1")
                          if path == "1inst-32frames-cpu-1.wav" else log)

    def test_consistently_missing_gpu_delivery_cannot_pass(self):
        with self.assertRaisesRegex(SystemExit, "GPU delivery gate failed"):
            self.exercise(frames=640, fewer=1)

    def test_over_budget_timing_cannot_be_hidden_by_clean_counters(self):
        with self.assertRaisesRegex(SystemExit, "duration exceeds"):
            self.exercise(elapsed_ns=670000)
        # Twenty samples remain in the last 32-frame block.
        with self.assertRaisesRegex(SystemExit, "duration exceeds"):
            self.exercise(elapsed_ns=450000)

    def test_worker_completion_may_be_ahead_of_delivery(self):
        summary = self.exercise(
            lambda path, log: log.replace("completed_blocks=1", "completed_blocks=2")
            if path == "1inst-32frames-gpu-2.wav" else log)
        self.assertEqual(len(summary["cells"]), 6)

    def test_aggregate_does_not_replace_primary_report(self):
        with self.assertRaises(SystemExit):
            self.exercise(lambda path, log: log.replace("\ngpu_blocks=", "\nmissing=")
                          if path == "4inst-64frames-gpu-2.wav" else log)

    def test_aggregate_totals_must_match(self):
        with self.assertRaises(SystemExit):
            self.exercise(lambda path, log: log.replace("total_gpu_blocks=4", "total_gpu_blocks=3"))

    def test_each_lane_block_count_must_match_primary_delivery(self):
        def alter(path, log):
            if path != "4inst-64frames-gpu-2.wav":
                return log
            return log.replace("index=1 stages=1 blocks=1 fallback=0",
                               "index=1 stages=1 blocks=2 fallback=0") \
                      .replace("total_gpu_blocks=4", "total_gpu_blocks=5")

        with self.assertRaisesRegex(SystemExit, "inconsistent telemetry for instance 1"):
            self.exercise(alter)

    def test_lane_identity_is_required(self):
        with self.assertRaisesRegex(SystemExit, "lane identity gate failed"):
            self.exercise(duplicate_lanes=True)


if __name__ == "__main__":
    unittest.main()
