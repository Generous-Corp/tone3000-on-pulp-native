"""Unit tests for the pure v0.0.5 A2 worker-review verifier."""

from __future__ import annotations

import hashlib
import json
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).parent))

import a2_worker_review as verifier
from verify_v004_publication import APPROVED_SDK_STAMPS_V005


MODEL = "Mac15,14"
OS_BUILD = "26C91"
GPU_NAME = "Apple M3 Ultra"
M5_MODEL = "Mac17,7"
M5_OS_BUILD = "26C62"
M5_GPU_NAME = "Apple M5 Max"
SDK_VERSION, SDK_SOURCE, DAWN = APPROVED_SDK_STAMPS_V005
PROVIDER_BUILD = "provider-build.7"
WORKER_SOURCE = "b" * 40
WORKER_EXE = "c" * 64
PRODUCER = "m3-worker-runner"
REVIEWER = "independent-reviewer"
RATES = (44_100, 48_000, 96_000)
BLOCKS = (32, 64, 128)

# Pinned directly from Clang's evaluated kWorkerTrialPlan in
# native/tools/A2WorkerTrialPlan.hpp. Keep this independent of the Python
# verifier, including the order, resampler phase and all per-lane counts.
_PLAN_FIELDS = (
    "tier", "sample_rate", "block_frames", "lanes", "measurement_seconds", "priority",
    "outer_callbacks", "cumulative_outer_frames", "nominal_timer_offset_ns",
    "expected_model_samples", "expected_model_quanta_per_lane", "expected_model_quanta_all_lanes",
)
_NATIVE_PLAN = (
    ("lite", 44100, 64, 4, 180, True, 124032, 7938048, 180001088435, 8640053, 67500, 270000),
    ("lite", 44100, 128, 4, 180, True, 62016, 7938048, 180001088435, 8640053, 67500, 270000),
    ("lite", 96000, 32, 4, 180, True, 540000, 17280000, 180000000000, 8640000, 67500, 270000),
    ("lite", 44100, 32, 1, 15, False, 20672, 661504, 15000090702, 720005, 5625, 5625),
    ("lite", 44100, 32, 4, 60, False, 82688, 2646016, 60000362811, 2880018, 22500, 90000),
    ("lite", 44100, 64, 1, 15, False, 10336, 661504, 15000090702, 720005, 5625, 5625),
    ("lite", 44100, 128, 1, 15, False, 5168, 661504, 15000090702, 720005, 5625, 5625),
    ("lite", 48000, 32, 1, 15, False, 22500, 720000, 15000000000, 720000, 5625, 5625),
    ("lite", 48000, 32, 4, 60, False, 90000, 2880000, 60000000000, 2880000, 22500, 90000),
    ("lite", 48000, 64, 1, 15, False, 11250, 720000, 15000000000, 720000, 5625, 5625),
    ("lite", 48000, 64, 4, 60, False, 45000, 2880000, 60000000000, 2880000, 22500, 90000),
    ("lite", 48000, 128, 1, 15, False, 5625, 720000, 15000000000, 720000, 5625, 5625),
    ("lite", 48000, 128, 4, 60, False, 22500, 2880000, 60000000000, 2880000, 22500, 90000),
    ("lite", 96000, 32, 1, 15, False, 45000, 1440000, 15000000000, 720000, 5625, 5625),
    ("lite", 96000, 64, 1, 15, False, 22500, 1440000, 15000000000, 720000, 5625, 5625),
    ("lite", 96000, 64, 4, 60, False, 90000, 5760000, 60000000000, 2880000, 22500, 90000),
    ("lite", 96000, 128, 1, 15, False, 11250, 1440000, 15000000000, 720000, 5625, 5625),
    ("lite", 96000, 128, 4, 60, False, 45000, 5760000, 60000000000, 2880000, 22500, 90000),
    ("full", 44100, 32, 1, 15, False, 20672, 661504, 15000090702, 720005, 5625, 5625),
    ("full", 44100, 32, 4, 60, False, 82688, 2646016, 60000362811, 2880018, 22500, 90000),
    ("full", 44100, 64, 1, 15, False, 10336, 661504, 15000090702, 720005, 5625, 5625),
    ("full", 44100, 64, 4, 60, False, 41344, 2646016, 60000362811, 2880018, 22500, 90000),
    ("full", 44100, 128, 1, 15, False, 5168, 661504, 15000090702, 720005, 5625, 5625),
    ("full", 44100, 128, 4, 60, False, 20672, 2646016, 60000362811, 2880018, 22500, 90000),
    ("full", 48000, 32, 1, 15, False, 22500, 720000, 15000000000, 720000, 5625, 5625),
    ("full", 48000, 32, 4, 60, False, 90000, 2880000, 60000000000, 2880000, 22500, 90000),
    ("full", 48000, 64, 1, 15, False, 11250, 720000, 15000000000, 720000, 5625, 5625),
    ("full", 48000, 64, 4, 60, False, 45000, 2880000, 60000000000, 2880000, 22500, 90000),
    ("full", 48000, 128, 1, 15, False, 5625, 720000, 15000000000, 720000, 5625, 5625),
    ("full", 48000, 128, 4, 60, False, 22500, 2880000, 60000000000, 2880000, 22500, 90000),
    ("full", 96000, 32, 1, 15, False, 45000, 1440000, 15000000000, 720000, 5625, 5625),
    ("full", 96000, 32, 4, 60, False, 180000, 5760000, 60000000000, 2880000, 22500, 90000),
    ("full", 96000, 64, 1, 15, False, 22500, 1440000, 15000000000, 720000, 5625, 5625),
    ("full", 96000, 64, 4, 60, False, 90000, 5760000, 60000000000, 2880000, 22500, 90000),
    ("full", 96000, 128, 1, 15, False, 11250, 1440000, 15000000000, 720000, 5625, 5625),
    ("full", 96000, 128, 4, 60, False, 45000, 5760000, 60000000000, 2880000, 22500, 90000),
)


def _json(value):
    return json.dumps(value, sort_keys=True, separators=(",", ":")).encode("utf-8")


def _cell(rate, block, instances):
    quanta = 112_500 * instances
    count = quanta - 100
    return {
        "host_sample_rate": rate,
        "host_block_size": block,
        "instances": instances,
        "paced_callbacks": 103_359 if (rate, block) == (44_100, 128) else 112_500,
        "delivery_us": [[5, count], [9, 100]],
        "summary": {"quanta": quanta, "worst_us": 9, "p95_us": 5, "p99_us": 5},
        "missed": 0,
        "late": 0,
        "invalid": 0,
        "passed": True,
    }


def _calibration(tier, model=MODEL, os_build=OS_BUILD, gpu_name=GPU_NAME):
    cells = []
    for rate in RATES:
        for block in BLOCKS:
            cells.append(_cell(rate, block, 4))
        cells.append(_cell(rate, 128, 1))
    return {
        "schema": "pulp.gpu-a2-calibration",
        "schema_version": 1,
        "synthetic": False,
        "measured_at": "2026-12-31T15:00:00Z",
        "sdk": {
            "revision": SDK_SOURCE,
            "modified": False,
            "dawn_revision": DAWN,
            "a2_program_sha256": "e" * 64,
        },
        "machine": {"hardware_model": model, "macos_build": os_build},
        "gpu": {
            "name": gpu_name,
            "vendor_id": 4203,
            "device_id": 0,
            "native_device_id": 0,
            "native_authenticated": True,
            "registry_id": "IOService:/AppleGPU/0",
        },
        "model": {"kind": tier, "sample_rate": 48_000, "block_size": 128, "slots": 3},
        "cells": cells,
    }


def _plan_trial(row, calibration_sha, index):
    lane_measurements = [
        {
            "submission_count": row["expected_model_quanta_per_lane"],
            "max_worker_submission_ns": 100 + index + lane,
            "shortest_outer_gap_ns": 1_000_000 - index - lane,
        }
        for lane in range(row["lanes"])
    ]
    return {
        **row,
        "raw_log_sha256": hashlib.sha256(f"raw-log-{index}".encode()).hexdigest(),
        "calibration_sha256": calibration_sha,
        "diagnostics": {name: 0 for name in verifier._DIAGNOSTIC_FIELDS},
        "lane_measurements": lane_measurements,
    }


def _fixture(model=MODEL, os_build=OS_BUILD, gpu_name=GPU_NAME):
    calibration_values = {tier: _json(_calibration(tier, model, os_build, gpu_name))
                          for tier in ("lite", "full")}
    calibration_digests = {tier: hashlib.sha256(raw).hexdigest() for tier, raw in calibration_values.items()}
    names = {
        tier: f"{model}-{os_build}-{tier}.json" for tier in ("lite", "full")
    }
    records = {names[tier]: calibration_values[tier] for tier in ("lite", "full")}
    trials = []
    for index, values in enumerate(_NATIVE_PLAN):
        row = dict(zip(_PLAN_FIELDS, values, strict=True))
        trials.append(_plan_trial(row, calibration_digests[row["tier"]], index))
    worker = {
        "schema": verifier._WORKER_SCHEMA,
        "release": "0.0.5",
        "producer": PRODUCER,
        "machine": {"hardware_model": model, "macos_build": os_build},
        "sdk": {
            "version": SDK_VERSION,
            "provider_build": PROVIDER_BUILD,
            "source_revision": SDK_SOURCE,
            "lead_blocks": 5,
        },
        "worker": {"executable_sha256": WORKER_EXE, "source_revision": WORKER_SOURCE},
        "trials": trials,
    }
    timing_records = []
    by_shape = {(t["tier"], t["sample_rate"], t["block_frames"], t["lanes"]): t["lane_measurements"]
                for t in trials}
    for tier in ("lite", "full"):
        timings = []
        for rate in RATES:
            for block in BLOCKS:
                row = {"sample_rate": rate, "block_frames": block}
                for label, lanes in (("single", 1), ("four", 4)):
                    group = by_shape[tier, rate, block, lanes]
                    row[label] = {
                        "submission_allowance_ns": 166,  # ceil(138 * 1.2)
                        "shortest_outer_gap_ns": min(lane["shortest_outer_gap_ns"] for lane in group),
                    }
                timings.append(row)
        timing_records.append({"filename": names[tier], "sha256": calibration_digests[tier], "timings": timings})
    timing = {
        "sdk_version": SDK_VERSION,
        "provider_build": PROVIDER_BUILD,
        "lead_blocks": 5,
        "records": timing_records,
    }
    worker_bytes = _json(worker)
    timing_bytes = _json(timing)
    review = {
        "schema": verifier._REVIEW_SCHEMA,
        "release": "0.0.5",
        "reviewer": REVIEWER,
        "independent": True,
        "verdict": "PASS",
        "worker_manifest_sha256": hashlib.sha256(worker_bytes).hexdigest(),
        "timing_input_sha256": hashlib.sha256(timing_bytes).hexdigest(),
    }
    review_bytes = _json(review)
    return worker_bytes, review_bytes, timing_bytes, records


class WorkerReviewTests(unittest.TestCase):
    def setUp(self):
        worker, review, timing, self.records = _fixture()
        self.worker = json.loads(worker)
        self.review = json.loads(review)
        self.timing = json.loads(timing)

    def verify(self, *, worker_bytes=None, refresh_review=True, **overrides):
        # Repin all affected inputs to exercise semantics, not a stale checksum.
        worker = _json(self.worker) if worker_bytes is None else worker_bytes
        timing = _json(self.timing)
        worker_sha = hashlib.sha256(worker).hexdigest()
        timing_sha = hashlib.sha256(timing).hexdigest()
        if refresh_review:
            self.review.update(worker_manifest_sha256=worker_sha, timing_input_sha256=timing_sha)
        review = _json(self.review)
        pins = dict(expected_worker_sha256=worker_sha, expected_timing_sha256=timing_sha,
                    expected_review_sha256=hashlib.sha256(review).hexdigest())
        return verifier.verify_worker_review(worker, review, timing, self.records, **(pins | overrides))

    def replace_record(self, tier, change):
        entry = next(r for r in self.timing["records"] if r["filename"].endswith(f"-{tier}.json"))
        record = json.loads(self.records[entry["filename"]])
        change(record)
        raw = _json(record)
        self.records[entry["filename"]] = raw
        entry["sha256"] = hashlib.sha256(raw).hexdigest()
        for trial in self.worker["trials"]:
            if trial["tier"] == tier:
                trial["calibration_sha256"] = entry["sha256"]

    def test_full_review_returns_bound_facts(self):
        result = self.verify()
        self.assertEqual(result["release"], "0.0.5")
        self.assertEqual(result["trial_count"], 36)
        self.assertEqual(result["hardware_model"], MODEL)
        self.assertEqual(result["reviewer"], REVIEWER)
        self.assertEqual(result["common_submission_allowance_ns"], 166)

    def test_model_program_is_per_tier_and_registry_id_may_change_on_restart(self):
        self.replace_record("full", lambda r: r["sdk"].update(a2_program_sha256="f" * 64))
        self.replace_record("full", lambda r: r["gpu"].update(registry_id="IOService:/AppleGPU/1"))
        self.verify()

    def test_plan_matches_native_reference(self):
        self.assertEqual(len(verifier._PLAN), 36)
        self.assertEqual(len(_NATIVE_PLAN), 36)
        for i, (actual, values) in enumerate(zip(verifier._PLAN, _NATIVE_PLAN)):
            self.assertEqual(set(actual), set(_PLAN_FIELDS))
            for field, expected in zip(_PLAN_FIELDS, values, strict=True):
                with self.subTest(index=i, field=field):
                    self.assertIs(type(actual[field]), type(expected))
                    self.assertEqual(actual[field], expected)
        self.assertEqual(sum(r["outer_callbacks"] for r in verifier._PLAN), 2_027_042)
        self.assertEqual(verifier._expected_model_samples(44_100, 32, 6), 210)

    def test_exact_plan_order_and_nominal_counts_are_required(self):
        trials = self.worker["trials"]
        trials[0]["outer_callbacks"] += 1
        with self.assertRaises(ValueError):
            self.verify()
        trials[0]["outer_callbacks"] -= 1
        trials[0], trials[1] = trials[1], trials[0]
        with self.assertRaises(ValueError):
            self.verify()
        trials.pop()
        with self.assertRaises(ValueError):
            self.verify()

    def test_reused_raw_trial_log_is_rejected(self):
        trials = self.worker["trials"]
        trials[35]["raw_log_sha256"] = trials[0]["raw_log_sha256"]
        with self.assertRaises(ValueError):
            self.verify()

    def test_every_diagnostic_counter_is_fail_closed(self):
        diagnostics = self.worker["trials"][7]["diagnostics"]
        for name in verifier._DIAGNOSTIC_FIELDS:
            diagnostics[name] = 1
            with self.subTest(name=name), self.assertRaises(ValueError):
                self.verify()
            diagnostics[name] = 0

    def test_single_and_four_lane_counts_and_positive_timing_are_strict(self):
        for idx in (3, 4):
            lanes = self.worker["trials"][idx]["lane_measurements"]
            for field in ("submission_count", "shortest_outer_gap_ns", "max_worker_submission_ns"):
                original = lanes[0][field]
                lanes[0][field] = 0
                with self.subTest(idx=idx, field=field), self.assertRaises(ValueError):
                    self.verify()
                lanes[0][field] = original
            lane = lanes.pop()
            with self.assertRaises(ValueError):
                self.verify()
            lanes.append(lane)

    def test_global_allowance_is_maximum_across_four_lanes_plus_ceil_margin(self):
        self.worker["trials"][4]["lane_measurements"][3]["max_worker_submission_ns"] = 999
        with self.assertRaises(ValueError):
            self.verify()
        for entry in self.timing["records"]:
            for row in entry["timings"]:
                for label in ("single", "four"):
                    row[label]["submission_allowance_ns"] = 1199
        self.assertEqual(self.verify()["common_submission_allowance_ns"], 1199)

    def test_timing_rows_bind_each_lane_group_gap_and_calibration_digest(self):
        group = self.timing["records"][0]["timings"][0]["four"]
        group["shortest_outer_gap_ns"] += 1
        with self.assertRaises(ValueError):
            self.verify()
        group["shortest_outer_gap_ns"] -= 1
        self.worker["trials"][0]["calibration_sha256"] = "c" * 64
        with self.assertRaises(ValueError):
            self.verify()

    def test_positive_gap_with_no_runtime_window_is_rejected(self):
        self.worker["trials"][4]["lane_measurements"][1]["shortest_outer_gap_ns"] = 1
        self.timing["records"][0]["timings"][0]["four"]["shortest_outer_gap_ns"] = 1
        with self.assertRaises(ValueError):
            self.verify()

    def test_review_binds_exact_bytes_and_independent_identity(self):
        for key, bad in (("worker_manifest_sha256", "f" * 64), ("timing_input_sha256", "f" * 64),
                         ("independent", False), ("verdict", "PASS "), ("verdict", "HOLD")):
            previous = self.review[key]
            self.review[key] = bad
            with self.subTest(key=key), self.assertRaises(ValueError):
                self.verify(refresh_review=False)
            self.review[key] = previous
        for name in (PRODUCER, PRODUCER.upper(), " " + PRODUCER, "ｍ" + PRODUCER[1:], " "):
            self.review["reviewer"] = name
            with self.subTest(name=name), self.assertRaises(ValueError):
                self.verify()

    def test_duplicate_keys_and_type_confusion_are_rejected(self):
        duplicate = _json(self.worker).replace(b'"release":"0.0.5"', b'"release":"0.0.5","release":"0.0.5"', 1)
        with self.assertRaises(ValueError):
            self.verify(worker_bytes=duplicate)
        self.worker["trials"][3]["lanes"] = True
        with self.assertRaises(ValueError):
            self.verify()
        self.worker["trials"][3]["lanes"] = 1
        self.timing["records"][0]["timings"][0]["single"]["submission_allowance_ns"] = 166.0
        with self.assertRaises(ValueError):
            self.verify()

    def test_non_m3_or_synthetic_calibration_is_rejected_even_with_new_hashes(self):
        for tier in ("lite", "full"):
            self.replace_record(tier, lambda r: r["gpu"].update(name="Other M3 Accelerator"))
        with self.assertRaises(ValueError):
            self.verify()
        for tier in ("lite", "full"):
            self.replace_record(tier, lambda r: r["gpu"].update(name="Apple M3 Ultra"))
        self.replace_record("lite", lambda r: r.update(synthetic=True))
        with self.assertRaises(ValueError):
            self.verify()

    def test_paired_but_unapproved_sdk_inputs_are_rejected(self):
        self.timing["sdk_version"] = self.worker["sdk"]["version"] = "1.316.0"
        with self.assertRaises(ValueError):
            self.verify()
        self.timing["sdk_version"] = self.worker["sdk"]["version"] = SDK_VERSION
        for tier in ("lite", "full"):
            self.replace_record(tier, lambda r: r["sdk"].update(dawn_revision="d" * 40))
        with self.assertRaises(ValueError):
            self.verify()
        self.worker["sdk"]["source_revision"] = "a" * 40
        for tier in ("lite", "full"):
            self.replace_record(tier, lambda r: r["sdk"].update(revision="a" * 40, dawn_revision=DAWN))
        with self.assertRaises(ValueError):
            self.verify()

    def assert_incomplete_tier(self, entry):
        # Exercise both the public API with fresh pins and the independent
        # release check, even though the generator already rejects missing keys.
        with self.assertRaises(ValueError):
            self.verify()
        name = entry["filename"]
        cells = json.loads(self.records[name])["cells"]
        with self.assertRaises(ValueError):
            verifier._require_tier_coverage(name, cells, entry["timings"])

    def test_missing_duplicate_and_incomplete_timing_rows_in_either_tier(self):
        for entry in self.timing["records"]:
            rows = entry["timings"]
            last = rows.pop()
            with self.subTest(tier=entry["filename"], missing="row"):
                self.assert_incomplete_tier(entry)
            rows.append(rows[0])
            with self.subTest(tier=entry["filename"], duplicate="row"):
                self.assert_incomplete_tier(entry)
            rows.append(last)
            with self.subTest(tier=entry["filename"], extra="row"):
                self.assert_incomplete_tier(entry)
            rows.pop()
            for lane in ("single", "four"):
                rows[-1] = {key: value for key, value in last.items() if key != lane}
                with self.subTest(tier=entry["filename"], missing=lane):
                    self.assert_incomplete_tier(entry)
            rows[-1] = last
        self.verify()

    def test_missing_or_duplicate_calibration_keys_in_either_tier(self):
        for entry in self.timing["records"]:
            name = entry["filename"]
            tier = json.loads(self.records[name])["model"]["kind"]
            original = json.loads(self.records[name])["cells"]
            self.replace_record(tier, lambda record: record["cells"].append(original[0]))
            with self.subTest(tier=tier, extra="cell"):
                self.assert_incomplete_tier(entry)
            for index in range(len(original)):
                cells = original.copy()
                cells.pop(index)
                self.replace_record(tier, lambda record: record.update(cells=cells))
                with self.subTest(tier=tier, missing=index):
                    self.assert_incomplete_tier(entry)
                cells.append(cells[-1])
                self.replace_record(tier, lambda record: record.update(cells=cells))
                with self.subTest(tier=tier, duplicate=index):
                    self.assert_incomplete_tier(entry)
            self.replace_record(tier, lambda record: record.update(cells=original))
        self.verify()

    def test_one_real_calibration_failure_rejects_the_full_review(self):
        def fail(record):
            record["cells"][5].update(passed=False, paced_callbacks=0, missed=1, delivery_us=[],
                                      summary=dict(quanta=0, worst_us=0, p95_us=0, p99_us=0))

        self.replace_record("full", fail)
        with self.assertRaisesRegex(ValueError, "failed calibration cell"):
            self.verify()

    def test_worker_binary_and_provider_build_are_required(self):
        self.worker["sdk"]["provider_build"] = "other.7"
        with self.assertRaises(ValueError):
            self.verify()
        self.worker["sdk"]["provider_build"] = PROVIDER_BUILD
        for key, original in self.worker["worker"].items():
            self.worker["worker"][key] = "0" * len(original)
            with self.subTest(key=key), self.assertRaises(ValueError):
                self.verify()
            self.worker["worker"][key] = original

    def test_calibration_bytes_are_bound_to_the_timing_manifest(self):
        self.records[next(iter(self.records))] += b" "
        with self.assertRaisesRegex(ValueError, "staged record hash mismatch"):
            self.verify()

    def test_no_exclusions_or_third_record(self):
        rows = self.timing["records"][0]["timings"]
        first = rows[0]
        rows[0] = {"sample_rate": 44_100, "block_frames": 32, "worker_unavailable_sha256": "f" * 64}
        with self.assertRaises(ValueError):
            self.verify()
        rows[0] = first
        self.records["extra.json"] = b"{}"
        with self.assertRaises(ValueError):
            self.verify()

    def test_digest_arguments_are_pins_for_all_three_inputs(self):
        for name in ("expected_worker_sha256", "expected_review_sha256", "expected_timing_sha256"):
            with self.subTest(name=name), self.assertRaises(ValueError):
                self.verify(**{name: "f" * 64})



class ExplicitTargetTests(unittest.TestCase):
    """The M3 default stays intact; M5 is accepted only when the caller asks."""

    M3 = (MODEL, OS_BUILD)
    M5 = (M5_MODEL, M5_OS_BUILD)

    @staticmethod
    def pins(worker, review, timing):
        return dict(expected_worker_sha256=hashlib.sha256(worker).hexdigest(),
                    expected_review_sha256=hashlib.sha256(review).hexdigest(),
                    expected_timing_sha256=hashlib.sha256(timing).hexdigest())

    def run_fixture(self, fixture, **target):
        worker, review, timing, records = fixture
        return verifier.verify_worker_review(worker, review, timing, records,
                                             **self.pins(worker, review, timing), **target)

    def test_m3_default_and_explicit_m3_agree(self):
        fixture = _fixture()
        default = self.run_fixture(fixture)
        explicit = self.run_fixture(fixture, expected_target=self.M3)
        self.assertEqual(default, explicit)
        self.assertEqual((default["hardware_model"], default["macos_build"]), self.M3)

    def test_explicit_m5_target_is_accepted_and_reported(self):
        result = self.run_fixture(_fixture(M5_MODEL, M5_OS_BUILD, M5_GPU_NAME), expected_target=self.M5)
        self.assertEqual((result["hardware_model"], result["macos_build"]), self.M5)
        self.assertEqual(result["record_names"],
                         (f"{M5_MODEL}-{M5_OS_BUILD}-full.json", f"{M5_MODEL}-{M5_OS_BUILD}-lite.json"))
        self.assertEqual(result["trial_count"], 36)

    def test_m5_bytes_are_rejected_without_an_explicit_m5_target(self):
        with self.assertRaisesRegex(ValueError, "expected v0.0.5 target"):
            self.run_fixture(_fixture(M5_MODEL, M5_OS_BUILD, M5_GPU_NAME))

    def test_m3_bytes_are_rejected_under_the_m5_target(self):
        with self.assertRaisesRegex(ValueError, "expected v0.0.5 target"):
            self.run_fixture(_fixture(), expected_target=self.M5)

    def test_m5_machine_with_the_m3_gpu_is_rejected(self):
        with self.assertRaisesRegex(ValueError, "Apple M5 Max"):
            self.run_fixture(_fixture(M5_MODEL, M5_OS_BUILD, GPU_NAME), expected_target=self.M5)

    def test_mixed_target_records_are_rejected(self):
        worker, review, timing, records = _fixture(M5_MODEL, M5_OS_BUILD, M5_GPU_NAME)
        m3_records = _fixture()[3]
        mixed = {f"{M5_MODEL}-{M5_OS_BUILD}-lite.json": records[f"{M5_MODEL}-{M5_OS_BUILD}-lite.json"],
                 f"{MODEL}-{OS_BUILD}-full.json": m3_records[f"{MODEL}-{OS_BUILD}-full.json"]}
        with self.assertRaisesRegex(ValueError, "canonical Lite and Full"):
            self.run_fixture((worker, review, timing, mixed), expected_target=self.M5)

    def test_unknown_or_malformed_targets_are_rejected_before_reading_bytes(self):
        fixture = _fixture()
        for target in (("Mac17,7", "26C91"), ("Mac15,14", "26C62"), ("Mac99,1", "26C62"),
                       ["Mac15,14", "26C91"], "Mac15,14-26C91", ("Mac15,14",),
                       ("Mac15,14", "26C91", "extra"), (b"Mac15,14", "26C91"), None):
            with self.subTest(target=target), self.assertRaisesRegex(ValueError, "expected_target"):
                self.run_fixture(fixture, expected_target=target)

    def test_the_approved_table_is_exactly_m3_and_m5(self):
        self.assertEqual(verifier._APPROVED_TARGETS, {
            self.M3: (GPU_NAME, 0x106B, 0),
            self.M5: (M5_GPU_NAME, 0x106B, 0),
        })


if __name__ == "__main__":
    unittest.main()
