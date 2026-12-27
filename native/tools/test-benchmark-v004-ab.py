#!/usr/bin/env python3
import importlib.util
import json
import tempfile
import unittest
from pathlib import Path

SOURCE = Path(__file__).with_name("benchmark-v004-ab.py")
SPEC = importlib.util.spec_from_file_location("benchmark", SOURCE)
BENCH = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(BENCH)


class BenchmarkGuardsTest(unittest.TestCase):
    def test_release_record_rejects_debug_and_dirty(self):
        with tempfile.TemporaryDirectory() as root:
            path = Path(root) / "build.json"
            path.write_text(json.dumps({"build": {"type": "Debug", "source_git_dirty": False}}))
            with self.assertRaises(ValueError):
                BENCH.release_record(path)
            path.write_text(json.dumps({"build": {"type": "Release", "source_git_dirty": True}}))
            with self.assertRaises(ValueError):
                BENCH.release_record(path)

    def test_qos_receipt_rejects_unknown_or_lowered_threads(self):
        with tempfile.TemporaryDirectory() as root:
            path = Path(root) / "qos.json"
            path.write_text(json.dumps({"threads": [{"id": 1, "lowered": None}]}))
            with self.assertRaises(ValueError):
                BENCH.qos_ok(path)
            path.write_text(json.dumps({"threads": [{"id": 1, "lowered": False}]}))
            self.assertEqual(BENCH.qos_ok(path)["threads"][0]["lowered"], False)

    def test_missing_or_silent_audio_is_rejected(self):
        with tempfile.TemporaryDirectory() as root:
            path = Path(root) / "bad.wav"
            path.write_bytes(b"not wav")
            with self.assertRaises(ValueError):
                BENCH.read_wav(path)


if __name__ == "__main__":
    unittest.main()
