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
SDK_VERSION, SDK_SOURCE, DAWN = APPROVED_SDK_STAMPS_V005
PROVIDER_BUILD = "provider-build.7"
WORKER_SOURCE = "b" * 40
WORKER_EXE = "c" * 64
PRODUCER = "m3-worker-runner"
REVIEWER = "independent-reviewer"
RATES = (44_100, 48_000, 96_000)
BLOCKS = (32, 64, 128)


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


def _calibration(tier):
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
        "machine": {"hardware_model": MODEL, "macos_build": OS_BUILD},
        "gpu": {
            "name": "Apple M3 Ultra",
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


def _fixture():
    calibration_values = {tier: _json(_calibration(tier)) for tier in ("lite", "full")}
    calibration_digests = {tier: hashlib.sha256(raw).hexdigest() for tier, raw in calibration_values.items()}
    names = {
        tier: f"{MODEL}-{OS_BUILD}-{tier}.json" for tier in ("lite", "full")
    }
    records = {names[tier]: calibration_values[tier] for tier in ("lite", "full")}
    trials = []
    for index, row in enumerate(verifier._PLAN):
        trials.append(_plan_trial(row, calibration_digests[row["tier"]], index))
    worker = {
        "schema": verifier._WORKER_SCHEMA,
        "release": "0.0.5",
        "producer": PRODUCER,
        "machine": {"hardware_model": MODEL, "macos_build": OS_BUILD},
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
        # Independent reference values from native/tools/test-a2-worker-plan.cpp.
        plan = verifier._PLAN
        shapes = [(tier, rate, block, lanes) for tier in ("lite", "full") for rate in RATES
                  for block in BLOCKS for lanes in (1, 4)]
        indexes = [shapes.index((r["tier"], r["sample_rate"], r["block_frames"], r["lanes"])) for r in plan]
        self.assertEqual(indexes, [3, 5, 13, *[i for i in range(36) if i not in (3, 5, 13)]])
        self.assertEqual(sum(r["outer_callbacks"] for r in plan), 2_027_042)
        self.assertEqual(plan[1]["expected_model_samples"], 8_640_053)
        self.assertEqual(plan[3]["nominal_timer_offset_ns"], 15_000_090_702)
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


if __name__ == "__main__":
    unittest.main()
