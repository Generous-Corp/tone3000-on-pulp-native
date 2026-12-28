import hashlib
import shutil
import subprocess
import tempfile
import json
from pathlib import Path
import sys
import unittest


sys.path.insert(0, str(Path(__file__).parent))
from a2_measured_timing import measured_header


MODEL = "Mac123,4"
OS_BUILD = "25A100a"
SDK = "1.320.0"
PROVIDER = "provider-build.7"
LITE = f"{MODEL}-{OS_BUILD}-lite.json"
FULL = f"{MODEL}-{OS_BUILD}-full.json"
RATES = (44_100, 48_000, 96_000)
BLOCKS = (32, 64, 128)


def _record(tier):
    cells = []
    for rate in RATES:
        for block in BLOCKS:
            cells.append(_cell(rate, block, 4))
        cells.append(_cell(rate, 128, 1))
    return {
        "schema": "pulp.gpu-a2-calibration",
        "schema_version": 1,
        "synthetic": False,
        "measured_at": "2026-12-27T12:34:56Z",
        "sdk": {
            "revision": "a" * 40,
            "modified": False,
            "dawn_revision": "b" * 40,
            "a2_program_sha256": "c" * 64,
        },
        "machine": {"hardware_model": MODEL, "macos_build": OS_BUILD},
        "gpu": {
            "name": "Apple GPU",
            "vendor_id": 0x106B,
            "device_id": 1234,
            "native_device_id": 1234,
            "native_authenticated": True,
            "registry_id": "IOService:/AppleGPU/0",
        },
        "model": {"kind": tier, "sample_rate": 48_000, "block_size": 128, "slots": 3},
        "cells": cells,
    }


def _cell(rate, block, instances):
    quanta = 112_500 * instances
    samples = [[5, quanta - 100], [9, 100]]
    return {
        "host_sample_rate": rate,
        "host_block_size": block,
        "instances": instances,
        "paced_callbacks": 10_000,
        "delivery_us": samples,
        "summary": {"quanta": quanta, "worst_us": 9, "p95_us": 5, "p99_us": 5},
        "missed": 0,
        "late": 0,
        "invalid": 0,
        "passed": True,
    }


def _manifest(timing_overrides=None):
    timing_overrides = timing_overrides or {}
    timings = []
    for rate in RATES:
        for block in BLOCKS:
            timing = {
                "sample_rate": rate,
                "block_frames": block,
                "single": {"submission_allowance_ns": 1_200, "shortest_outer_gap_ns": 50_000},
                "four": {"submission_allowance_ns": 1_200, "shortest_outer_gap_ns": 40_000},
            }
            timing.update(timing_overrides.get((rate, block), {}))
            timings.append(timing)
    raw_records = {LITE: _json(_record("lite")), FULL: _json(_record("full"))}
    return raw_records, {
        "sdk_version": SDK,
        "provider_build": PROVIDER,
        "records": [
            {"filename": name, "sha256": hashlib.sha256(raw).hexdigest(), "timings": timings}
            for name, raw in raw_records.items()
        ],
    }


def _json(value):
    return json.dumps(value, sort_keys=True, separators=(",", ":")).encode("utf-8")


class MeasuredTimingHeaderTest(unittest.TestCase):
    def setUp(self):
        self.records, manifest = _manifest()
        self.manifest = _json(manifest)
        self.pins = {name: hashlib.sha256(raw).hexdigest() for name, raw in self.records.items()}

    def generate(self, manifest=None, pins=None, records=None):
        return measured_header(
            self.manifest if manifest is None else manifest,
            self.pins if pins is None else pins,
            self.records if records is None else records,
            SDK,
            PROVIDER,
        )

    def test_registry_id_changes_at_restart_but_stable_device_identity_is_required(self):
        def compare(**changes):
            record = json.loads(self.records[FULL])
            record["gpu"].update(changes)
            raw = _json(record)
            digest = hashlib.sha256(raw).hexdigest()
            manifest = json.loads(self.manifest)
            manifest["records"][1]["sha256"] = digest
            return self.generate(_json(manifest), {**self.pins, FULL: digest}, {**self.records, FULL: raw})

        # The original digest still covers the complete record including the registry ID.
        self.assertNotEqual(compare(registry_id="456"), self.generate())
        for changes in (dict(name="Other GPU"), dict(vendor_id=123),
                        dict(device_id=1235, native_device_id=1235)):
            with self.subTest(changes=changes), self.assertRaisesRegex(ValueError, "target GPU"):
                compare(**changes)
        with self.assertRaisesRegex(ValueError, "native_authenticated"):
            compare(native_authenticated=False)

    def test_emits_sorted_records_cells_and_timings_deterministically(self):
        first = self.generate()
        second = self.generate(self.manifest)
        self.assertEqual(first, second)
        text = first.decode("utf-8")
        self.assertIn('#include "A2TimingSelection.hpp"', text)
        self.assertIn("a2MeasuredTimingApprovals", text)
        self.assertLess(text.index(FULL), text.index(LITE))
        self.assertEqual(text.count("{44100, 32, 4, 9, 10000, 450000, true}"), 2)
        self.assertEqual(text.count("{44100, 32, {1200, 50000}, {1200, 40000}}"), 2)

    @unittest.skipUnless(sys.platform == "darwin" and shutil.which("clang++"), "Apple Clang required")
    def test_generated_table_initializes_the_real_selector_types(self):
        source = Path(__file__).resolve().parents[2] / "native" / "src"
        with tempfile.TemporaryDirectory() as directory:
            header = Path(directory) / "A2MeasuredTimingApprovals.hpp"
            header.write_bytes(self.generate())
            result = subprocess.run(
                ["clang++", "-std=c++23", "-fsyntax-only", "-I", str(source), "-I", directory, "-x", "c++", "-"],
                input='''#include "A2MeasuredTimingApprovals.hpp"
using t3k::a2::a2MeasuredTimingApprovals;
static_assert(a2MeasuredTimingApprovals.size() == 2);
static_assert(a2MeasuredTimingApprovals[0].timings[8].four.submission_allowance_ns == 1200);
static_assert(a2MeasuredTimingApprovals[1].cells[11].instances == 4);
''', capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stderr)

    def test_keep_observation_above_nominal_for_selector_clamp(self):
        manifest = json.loads(self.manifest)
        manifest["records"][0]["timings"][0]["single"]["shortest_outer_gap_ns"] = 725_625
        self.assertIn(b"{44100, 32, {1200, 725625}, {1200, 40000}}",
                      self.generate(manifest=_json(manifest)))

    def test_match_the_sdk_record_size_string_and_histogram_limits(self):
        def use(data):
            digest = hashlib.sha256(data).hexdigest()
            manifest = json.loads(self.manifest)
            manifest["records"][0]["sha256"] = digest
            return self.generate(_json(manifest), {**self.pins, LITE: digest}, {**self.records, LITE: data})

        largest = self.records[LITE].ljust(1 << 20, b" ")
        use(largest)
        with self.subTest(field="bytes"), self.assertRaisesRegex(ValueError, "size"):
            use(largest + b" ")
        record = json.loads(self.records[LITE])
        for field in ("registry_id", "name"):
            record["gpu"][field] = "é" * 128
            # Only the registry ID can differ between the two records.
            if field == "registry_id":
                use(_json(record))
            record["gpu"][field] += "0"
            with self.subTest(field=field), self.assertRaisesRegex(ValueError, "256"):
                use(_json(record))
            record["gpu"][field] = json.loads(self.records[LITE])["gpu"][field]
        cell = record["cells"][0]
        for count in ((1 << 32) - 1, 1 << 32):
            cell["delivery_us"] = [[5, count]]
            cell["summary"] = dict(quanta=count, p95_us=5, p99_us=5, worst_us=5)
            if count < 1 << 32:
                use(_json(record))
            else:
                with self.subTest(field="count"), self.assertRaisesRegex(ValueError, "bin count"):
                    use(_json(record))

    def test_rejects_unrepresentable_or_inconsistent_observations(self):
        for key, value in (("shortest_outer_gap_ns", 1 << 65), ("shortest_outer_gap_ns", 0)):
            with self.subTest(value=value):
                manifest = json.loads(self.manifest)
                manifest["records"][0]["timings"][0]["single"][key] = value
                with self.assertRaises(ValueError):
                    self.generate(manifest=_json(manifest))
        for field, value in (("revision", "unversioned"), ("revision", "0" * 40),
                             ("revision", "e" * 40), ("dawn_revision", "d" * 40)):
            with self.subTest(field=field, value=value):
                record = json.loads(self.records[LITE])
                record["sdk"][field] = value
                records = dict(self.records, **{LITE: _json(record)})
                pins = {name: hashlib.sha256(raw).hexdigest() for name, raw in records.items()}
                manifest = json.loads(self.manifest)
                manifest["records"][0]["sha256"] = pins[LITE]
                with self.assertRaises(ValueError):
                    self.generate(manifest=_json(manifest), pins=pins, records=records)

    def test_requires_manifest_pin_and_staged_record_bijection(self):
        with self.assertRaisesRegex(ValueError, "hash mismatch"):
            bad = dict(self.records)
            bad[LITE] = bad[LITE] + b"x"
            self.generate(records=bad)
        with self.assertRaisesRegex(ValueError, "same filenames"):
            self.generate(pins={LITE: self.pins[LITE]})
        with self.assertRaisesRegex(ValueError, "digest mismatch"):
            manifest = json.loads(self.manifest)
            manifest["records"][0]["sha256"] = "0" * 64
            self.generate(manifest=_json(manifest))

    def test_rejects_duplicate_noncanonical_and_bool_numeric_entries(self):
        manifest = json.loads(self.manifest)
        manifest["records"][0]["timings"][0]["sample_rate"] = True
        with self.assertRaisesRegex(ValueError, "nonnegative integer"):
            self.generate(manifest=_json(manifest))

        manifest = json.loads(self.manifest)
        manifest["records"][0]["timings"][1] = manifest["records"][0]["timings"][0]
        with self.assertRaisesRegex(ValueError, "duplicate timing"):
            self.generate(manifest=_json(manifest))

        manifest = json.loads(self.manifest)
        manifest["records"][0]["filename"] = "Mac123,4-25A100a-LITE.json"
        with self.assertRaisesRegex(ValueError, "canonical"):
            self.generate(manifest=_json(manifest))

    def test_rejects_synthetic_or_corrupted_delivery_summary(self):
        record = json.loads(self.records[LITE])
        record["synthetic"] = True
        records = dict(self.records)
        records[LITE] = _json(record)
        pins = dict(self.pins)
        pins[LITE] = hashlib.sha256(records[LITE]).hexdigest()
        manifest = json.loads(self.manifest)
        manifest["records"][0]["sha256"] = pins[LITE]
        with self.assertRaisesRegex(ValueError, "synthetic"):
            self.generate(manifest=_json(manifest), pins=pins, records=records)

        record = json.loads(self.records[LITE])
        record["cells"][0]["summary"]["worst_us"] = 8
        records[LITE] = _json(record)
        pins[LITE] = hashlib.sha256(records[LITE]).hexdigest()
        manifest["records"][0]["sha256"] = pins[LITE]
        with self.assertRaisesRegex(ValueError, "summary"):
            self.generate(manifest=_json(manifest), pins=pins, records=records)

    def test_requires_common_allowance_for_each_target_and_both_tiers(self):
        manifest = json.loads(self.manifest)
        manifest["records"][1]["timings"][0]["four"]["submission_allowance_ns"] = 1_201
        with self.assertRaisesRegex(ValueError, "common"):
            self.generate(manifest=_json(manifest))

        manifest = json.loads(self.manifest)
        manifest["records"].pop()
        records = {LITE: self.records[LITE]}
        pins = {LITE: self.pins[LITE]}
        with self.assertRaisesRegex(ValueError, "both lite and full"):
            self.generate(manifest=_json(manifest), records=records, pins=pins)


if __name__ == "__main__":
    unittest.main()
