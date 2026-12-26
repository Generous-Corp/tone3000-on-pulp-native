"""Synthetic telemetry regressions. These are not runtime qualification receipts."""
import json
import runpy
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

matrix = runpy.run_path(str(Path(__file__).with_name("compare-hosted-gpu.py")))["main"]


class MatrixTest(unittest.TestCase):
    def exercise(self, change=lambda path, log: log, duplicate_lanes=False, frames=512):
        def render(cmd, stdout, **kwargs):
            wav, timing = Path(cmd[3]), Path(cmd[4])
            gpu = int("--gpu" in cmd)
            count = int(cmd[cmd.index("--instances") + 1])
            samples = bytearray(frames * 8)
            for lane in range(1, count + 1):
                lane_value = 0.125 if duplicate_lanes else 0.125 * lane
                struct.pack_into("<ff", samples, gpu * 384 * 8, lane_value, lane_value)
                out = wav if lane == 1 else Path(f"{wav.with_suffix('')}-lane-{lane}.wav")
                out.write_bytes(struct.pack("<4sI8sIHHIIHH4sI", b"RIFF", len(samples) + 36,
                                            b"WAVEfmt ", 16, 3, 2, 48000, 384000, 8, 32,
                                            b"data", len(samples)) + samples)
            block = int(cmd[cmd.index("--block") + 1])
            timing.write_text("12000\n" * ((frames + block - 1) // block))
            log = ("scheduled_deadline_misses=0 max_callback_start_delay_ns=1 max_completion_lateness_ns=0\n"
                   f"host_rate=48000 total_latency_samples={384 * gpu} gpu_stages={gpu} reference_chain_delay=0\n")
            log += "callback_overruns=0\n"
            if gpu:
                log += "gpu_blocks=1 fallback_blocks=0 completed_blocks=1 recovery_reason=0 added_latency_samples=384\n"
            if count > 1:
                for i in range(count):
                    log += f"instance_gpu index={i} stages={gpu} blocks={gpu} fallback=0\n"
                log += (f"instances={count} gpu_instances={count * gpu} total_gpu_blocks={count * gpu} "
                        "total_fallback_blocks=0 callback_overruns=0\n")
            stdout.write(change(wav.name, log))

        with tempfile.TemporaryDirectory() as tmp, patch("subprocess.run", side_effect=render), \
                patch.dict(matrix.__globals__, validate_a1_model=lambda _: None,
                           validate_stereo_48k_input=lambda _: frames), \
                patch.object(sys, "argv", ["matrix", __file__, __file__, __file__, tmp]):
            matrix()
            return json.loads((Path(tmp) / "summary.json").read_text(), parse_constant=self.fail)

    def test_exact_residual_is_strict_json(self):
        cells = self.exercise()["cells"]
        self.assertEqual(len(cells), 6)
        self.assertTrue(all(cell["peak_residual_dbfs"] is None for cell in cells))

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
