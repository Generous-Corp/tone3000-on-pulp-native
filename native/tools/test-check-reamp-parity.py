"""Exercise the reamp checker CLI with small 48 kHz float WAVs."""

import json
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

FRAMES = 8


def wav(last, channels):
    data = bytes(4 * (FRAMES * channels - 1)) + struct.pack("<f", last)
    return struct.pack("<4sI8sIHHIIHH4sI", b"RIFF", 36 + len(data), b"WAVEfmt ",
                       16, 3, channels, 48000, 48000 * 4 * channels, 4 * channels, 32,
                       b"data", len(data)) + data


class ReampParityTest(unittest.TestCase):
    def compare(self, reference, candidate, report_only, channels=1):
        with tempfile.TemporaryDirectory() as directory:
            cpu, gpu = Path(directory) / "cpu", Path(directory) / "gpu"
            for folder, level in ((cpu, reference), (gpu, candidate)):
                folder.mkdir()
                (folder / "1.wav").write_bytes(wav(0.5, channels))
                (folder / "2.wav").write_bytes(wav(level, channels))
            checker = Path(__file__).with_name("check-reamp-parity.py")
            args = [sys.executable, "-B", checker, cpu, gpu, "--frames", str(FRAMES),
                    "--tracks", "2", "--channels", str(channels)]
            if report_only:
                args.append("--report-only")
            return subprocess.run(args, capture_output=True, text=True, timeout=10)

    def test_silent_track_invalid_even_below_residual_threshold(self):
        for report_only in (False, True):
            for reference, candidate in ((1e-6, 0.0), (0.0, 1e-6), (0.0, 0.0)):
                with self.subTest(report_only=report_only, reference=reference, candidate=candidate):
                    result = self.compare(reference, candidate, report_only)
                    self.assertEqual(result.returncode, 2, result.stdout)
                    self.assertIn("2.wav: silent audio", result.stderr)
                    self.assertEqual(result.stdout, "")

    def test_matched_quiet_tail_in_one_stereo_channel_is_valid(self):
        for report_only in (False, True):
            with self.subTest(report_only=report_only):
                result = self.compare(-1e-6, -1e-6, report_only, channels=2)
                self.assertEqual(result.returncode, 0, result.stderr)
                report = json.loads(result.stdout)
                self.assertTrue(report["passed"])
                self.assertIsNone(report["peak_residual_dbfs"])

    def test_quiet_nonsilent_difference_below_threshold_passes(self):
        result = self.compare(2e-6, 1e-6, report_only=False)
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(result.stdout)
        self.assertTrue(report["passed"])
        self.assertAlmostEqual(report["peak_residual_dbfs"], -120.0, places=4)

    def test_report_only_relaxes_only_the_residual_threshold(self):
        for report_only in (False, True):
            with self.subTest(report_only=report_only):
                result = self.compare(0.5, 0.25, report_only)
                self.assertEqual(result.returncode, 0 if report_only else 1, result.stderr)
                report = json.loads(result.stdout)
                self.assertFalse(report["passed"])
                self.assertEqual(report["worst_track"], 2)
                self.assertEqual(report["peak_residual"], 0.25)


if __name__ == "__main__":
    unittest.main()
