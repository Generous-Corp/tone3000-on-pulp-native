import copy
import hashlib
import shutil
import struct
import subprocess
import tempfile
import json
from pathlib import Path
import sys
import unittest


sys.path.insert(0, str(Path(__file__).parent))
from a2_measured_timing import (
    _failed_submission_window,
    measured_header,
    timing_link_blob,
    timing_link_checksum,
)
from stage_a2_timing import timing_identity


MODEL = "Mac17,7"
OS_BUILD = "26C62"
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
            "name": "Apple M5 Max",
            "vendor_id": 0x106B,
            "device_id": 0,
            "native_device_id": 0,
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
        "paced_callbacks": 103_359 if (rate, block) == (44_100, 128) else 112_500,
        "delivery_us": samples,
        "summary": {"quanta": quanta, "worst_us": 9, "p95_us": 5, "p99_us": 5},
        "missed": 0,
        "late": 0,
        "invalid": 0,
        "passed": True,
    }


def _fail(cell, **errors):
    # Use an independent anchor instead of computing expectations with the
    # function under test. Only measured submission callbacks count.
    lanes = cell["instances"]
    callbacks = 200 if lanes == 1 else 100
    double = (cell["host_sample_rate"], cell["host_block_size"]) == (44_100, 128)
    submitted = (345 + callbacks) * 48_000 // 44_100 - 375 if double else callbacks
    quanta = submitted * lanes
    p95 = (quanta * 95 + 99) // 100
    p99 = (quanta * 99 + 99) // 100
    samples = [[5, p95], [7, p99 - p95], [31, quanta - p99]]
    cell.update(passed=False, paced_callbacks=callbacks, delivery_us=samples,
                summary=dict(quanta=quanta, worst_us=31, p95_us=5, p99_us=7), **errors)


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
        "lead_blocks": 5,
        "records": [
            {"filename": name, "sha256": hashlib.sha256(raw).hexdigest(), "timings": copy.deepcopy(timings)}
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

    def inputs(self, raw, name=LITE):
        # Change the staged bytes, manifest and independent pin together so a
        # stale SHA cannot mask a missing semantic check.
        digest = hashlib.sha256(raw).hexdigest()
        manifest = json.loads(self.manifest)
        entry = next(row for row in manifest["records"] if row["filename"] == name)
        entry["sha256"] = digest
        return manifest, {**self.pins, name: digest}, {**self.records, name: raw}

    def repinned(self, raw):
        manifest, pins, records = self.inputs(raw)
        return self.generate(_json(manifest), pins, records)

    def assert_rejected(self, manifest, pins, records, reason):
        data = _json(manifest)
        with self.assertRaisesRegex(ValueError, reason):
            self.generate(data, pins, records)
        with self.assertRaisesRegex(ValueError, reason):
            timing_link_blob(data, records, SDK, PROVIDER, "a" * 64, hashlib.sha256(data).hexdigest(), b"id")

    @staticmethod
    def exclude(entry, index, digest="bc" * 32):
        pair = entry["timings"][index]
        entry["timings"][index] = {
            "sample_rate": pair["sample_rate"], "block_frames": pair["block_frames"],
            "worker_unavailable_sha256": digest}

    def test_worker_lead_is_mandatory_and_matches_runtime(self):
        for value in (None, 3, 4, 6, True, 5.0, "5"):
            with self.subTest(lead=value):
                manifest = json.loads(self.manifest)
                if value is None:
                    del manifest["lead_blocks"]
                else:
                    manifest["lead_blocks"] = value
                self.assert_rejected(manifest, self.pins, self.records, "lead_blocks")
        self.assertIn(b"static_assert(a2LeadBlocks == 5);", self.generate())

    def test_explicit_worker_exclusion_binds_digest_to_one_tier_and_shape(self):
        manifest = json.loads(self.manifest)
        entry = next(r for r in manifest["records"] if r["filename"] == FULL)
        checksums = set()
        for digest in ("bc" * 32, "de" * 32):
            self.exclude(entry, 4, digest)
            data = _json(manifest)
            header = self.generate(data)
            self.assertIn(b"{48000, 64, {}, {}, {", header)
            self.assertEqual(header.count(b"{48000, 64, {1200, 50000}, {1200, 40000}}"), 1)
            timing = hashlib.sha256(data).hexdigest()
            calib = "a" * 64
            blob = timing_link_blob(data, self.records, SDK, PROVIDER, calib, timing,
                                    timing_identity(calib, timing, header))
            self.assertEqual(blob.count(struct.pack("<IIQQQQ32s", 48000, 64, 0, 0, 0, 0,
                                                    bytes.fromhex(digest))), 1)
            checksums.add(timing_link_checksum(blob))
        self.assertEqual(len(checksums), 2)

    def test_checksum_rejects_wrong_magic_with_valid_version_and_rows(self):
        blob = timing_link_blob(self.manifest, self.records, SDK, PROVIDER, "a" * 64,
                                hashlib.sha256(self.manifest).hexdigest(), b"id")
        self.assertIsInstance(timing_link_checksum(blob), int)
        for location in (0, 31):  # first byte and padding in the 32-byte magic
            changed = bytearray(blob)
            changed[location] ^= 1
            with self.subTest(location=location), self.assertRaisesRegex(ValueError, "invalid linked timing blob"):
                timing_link_checksum(bytes(changed))

    def test_worker_unavailable_rejects_absent_or_contradictory_proof(self):
        for digest in ("", "0" * 64, "A" * 64, "1" * 63, 5, None):
            manifest = json.loads(self.manifest)
            self.exclude(manifest["records"][0], 4, digest)
            self.assert_rejected(manifest, self.pins, self.records, "worker_unavailable_sha256")
        for key in ("single", "four", "extra"):
            manifest = json.loads(self.manifest)
            entry = manifest["records"][0]
            original = entry["timings"][4]
            self.exclude(entry, 4)
            entry["timings"][4][key] = original.get(key, True)
            self.assert_rejected(manifest, self.pins, self.records, "timings")
        manifest = json.loads(self.manifest)
        for entry, digest in zip(manifest["records"], ("a" * 64, "b" * 64)):
            self.exclude(entry, 0, digest)
        self.assert_rejected(manifest, self.pins, self.records, "worker manifest")

    def test_worker_exclusion_cannot_hide_the_last_good_calibration_pair(self):
        record = _record("lite")
        for cell in record["cells"]:
            if cell["instances"] == 4 and (cell["host_sample_rate"], cell["host_block_size"]) != (48000, 64):
                _fail(cell, invalid=1)
        manifest, pins, records = self.inputs(_json(record))
        entry = next(r for r in manifest["records"] if r["filename"] == LITE)
        self.exclude(entry, 4)
        self.assert_rejected(manifest, pins, records, "no selectable timing window")

    def test_last_worker_pair_needs_a_strict_integer_window(self):
        # 9 us plus reserve and allowance requires 12,000 ns. At 48 kHz/64
        # that spans ten callbacks. At 44.1 kHz/32 it spans eighteen.
        for index, low in ((4, 1200), (0, 667)):
            for lane in ("single", "four"):
                with self.subTest(index=index, lane=lane):
                    manifest = json.loads(self.manifest)
                    entry = manifest["records"][0]
                    for i in range(9):
                        if i != index:
                            self.exclude(entry, i)
                    measured = entry["timings"][index][lane]
                    for gap in (1, low + 1):
                        measured["shortest_outer_gap_ns"] = gap
                        self.assert_rejected(manifest, self.pins, self.records, "no selectable timing window")
                    measured["shortest_outer_gap_ns"] = low + 2
                    data = _json(manifest)
                    header = self.generate(data)
                    self.assertEqual(header.count(b"{}, {}, {"), 8)
                    blob = timing_link_blob(data, self.records, SDK, PROVIDER, "a" * 64,
                                            hashlib.sha256(data).hexdigest(), b"id")
                    self.assertEqual(blob.count(bytes.fromhex("bc" * 32)), 8)
                    self.exclude(entry, index)
                    self.assert_rejected(manifest, self.pins, self.records, "no selectable timing window")

    def test_tight_measurements_are_preserved_only_with_a_usable_neighbor(self):
        manifest = json.loads(self.manifest)
        pairs = manifest["records"][1]["timings"]
        for pair in pairs:
            pair["four"]["shortest_outer_gap_ns"] = 1
        self.assert_rejected(manifest, self.pins, self.records, "no selectable timing window")
        pairs[-1]["four"]["shortest_outer_gap_ns"] = 40_000
        data = _json(manifest)
        self.assertEqual(self.generate(data).count(b"{1200, 50000}, {1200, 1}"), 8)
        blob = timing_link_blob(data, self.records, SDK, PROVIDER, "a" * 64,
                                hashlib.sha256(data).hexdigest(), b"id")
        self.assertEqual(blob.count(struct.pack("<QQQQ32s", 1200, 50000, 1200, 1, bytes(32))), 8)

    def test_last_pair_caps_both_delivery_dependencies_at_the_host_period(self):
        for index in (5, 7):  # Exact four-stream cell or 128-frame baseline at 48 kHz.
            record = _record("lite")
            cell = record["cells"][index]
            cell["delivery_us"][-1][0] = cell["summary"]["worst_us"] = 11111
            manifest, pins, records = self.inputs(_json(record))
            entry = manifest["records"][0]
            for i in range(9):
                if i != 4:
                    self.exclude(entry, i)
            # 13,334,400 ns fits the observed gaps but exceeds ten host periods.
            for lane in ("single", "four"):
                entry["timings"][4][lane]["shortest_outer_gap_ns"] = 2_000_000
            self.assert_rejected(manifest, pins, records, "no selectable timing window")

    def test_failed_four_preserves_record_identity_and_linked_observations(self):
        record = _record("full")
        failed = record["cells"][5]
        _fail(failed, missed=1, late=8)
        failed_callbacks = failed["paced_callbacks"]
        failed_quanta = failed["summary"]["quanta"]
        record["cells"].reverse()
        raw = _json(record) + b"\n"
        manifest, pins, records = self.inputs(raw, FULL)
        manifest["sdk_version"] = sdk = "1.321.0"
        data = _json(manifest)
        header = measured_header(data, pins, records, sdk, PROVIDER)
        digest = hashlib.sha256(raw).digest()
        self.assertIn(f'{{"{FULL}", "{digest.hex()}", "full"'.encode(), header)
        self.assertEqual(header.count(b", false}"), 1)
        self.assertIn(f"{{48000, 64, 4, 31, {failed_callbacks}, {failed_quanta}, false}}".encode(), header)
        self.assertEqual(header.count(b"{48000, 64, 4, 9, 112500, 450000, true}"), 1)
        self.assertEqual(header.count(b"{48000, 128, 1, 9, 112500, 112500, true}"), 2)
        self.assertEqual(header.count(b"{48000, 64, {1200, 50000}, {1200, 40000}}"), 2)

        # Decode the v3 layout independently of the generator constants.
        calibration = "a" * 64
        timing = hashlib.sha256(data).hexdigest()
        identity = timing_identity(calibration, timing, header)
        blob = timing_link_blob(data, records, sdk, PROVIDER, calibration, timing, identity)
        record_prefix = struct.Struct("<128s32s8s")
        cell = struct.Struct("<IIIIQQQB7x")
        pair = struct.Struct("<IIQQQQ32s")
        stride = record_prefix.size + 12 * cell.size + 9 * pair.size
        prefix = struct.pack("<32sIIII32s32s256s", b"T3K-A2-TIMING-LINK-v3", 3, 2, stride,
                             len(identity), bytes.fromhex(calibration), bytes.fromhex(timing), identity)
        self.assertEqual(blob[:len(prefix)], prefix)
        self.assertEqual(len(blob), len(prefix) + 2 * stride)
        full = len(prefix)
        cells = full + record_prefix.size
        self.assertEqual(blob[full:cells], record_prefix.pack(FULL.encode(), digest, b"full"))
        self.assertEqual(cell.unpack_from(blob, cells + 5 * cell.size),
                         (48000, 64, 4, 0, 31, failed_callbacks, failed_quanta, 0))
        self.assertEqual(pair.unpack_from(blob, cells + 12 * cell.size + 4 * pair.size),
                         (48000, 64, 1200, 50000, 1200, 40000, bytes(32)))
        self.assertEqual(records[FULL], raw)
        with self.assertRaisesRegex(ValueError, "hash mismatch"):
            measured_header(data, pins, {**records, FULL: raw.rstrip()}, sdk, PROVIDER)

    def test_full_length_failure_stays_false_only_on_its_host_and_tier(self):
        record = _record("full")
        record["cells"][5].update(paced_callbacks=112_500, passed=False, invalid=1)
        manifest, pins, records = self.inputs(_json(record), FULL)
        for entry in list(manifest["records"]):
            name = entry["filename"].replace(MODEL, "Mac9,6")
            other = json.loads(self.records[entry["filename"]])
            other["machine"]["hardware_model"] = "Mac9,6"
            records[name] = _json(other)
            pins[name] = hashlib.sha256(records[name]).hexdigest()
            manifest["records"].append(dict(entry, filename=name, sha256=pins[name]))
        header = self.generate(_json(manifest), pins, records)
        self.assertEqual(header.count(b"{48000, 64, 4, 9, 112500, 450000, false}"), 1)
        self.assertEqual(header.count(b"{48000, 64, 4, 9, 112500, 450000, true}"), 3)

    def test_each_record_needs_a_passed_baseline_and_exact_four_at_the_same_rate(self):
        record = _record("lite")
        for cell in record["cells"]:
            if cell["instances"] == 1 and cell["host_sample_rate"] != 48_000:
                _fail(cell, invalid=1)
            elif cell["host_sample_rate"] == 48_000 and cell["host_block_size"] != 64 and cell["instances"] == 4:
                _fail(cell, late=1)
        # Only 48 kHz / 64 remains. Losing either dependency eliminates it,
        # even with passing x4 cells at other rates and a healthy Full tier.
        header = self.repinned(_json(record))
        failed = next(cell for cell in record["cells"]
                      if cell["host_sample_rate"] == 44_100 and cell["instances"] == 1)
        self.assertIn(f"{{44100, 128, 1, 31, {failed['paced_callbacks']}, {failed['summary']['quanta']}, false}}".encode(), header)
        self.assertEqual(header.count(b", false}"), 4)
        for index in (5, 7):
            broken = json.loads(_json(record))
            _fail(broken["cells"][index], missed=1)
            with self.subTest(index=index):
                self.assert_rejected(*self.inputs(_json(broken)), "no eligible")

    def test_at_start_refusal_has_zero_samples_but_retains_its_shape(self):
        record = _record("lite")
        cell = record["cells"][5]
        cell.update(passed=False, paced_callbacks=0, missed=1, delivery_us=[],
                    summary=dict(quanta=0, worst_us=0, p95_us=0, p99_us=0))
        self.assertIn(b"{48000, 64, 4, 0, 0, 0, false}", self.repinned(_json(record)))
        cell["summary"]["worst_us"] = 1
        self.assert_rejected(*self.inputs(_json(record)), "summary")

    def test_failed_terminal_capacity_tracks_phase_for_every_shape_and_lane_count(self):
        for index, original in enumerate(_record("lite")["cells"]):
            record = _record("lite")
            cell = record["cells"][index]
            callbacks = 10_000
            submitted, terminal = _failed_submission_window(
                cell["host_sample_rate"], cell["host_block_size"], callbacks)
            while not terminal:
                callbacks += 1
                submitted, terminal = _failed_submission_window(
                    cell["host_sample_rate"], cell["host_block_size"], callbacks)
            lanes = cell["instances"]
            total = submitted * lanes
            cell.update(
                passed=False,
                paced_callbacks=callbacks,
                delivery_us=[[5, total]],
                summary=dict(quanta=total, worst_us=5, p95_us=5, p99_us=5),
                missed=terminal * lanes,
            )
            with self.subTest(rate=cell["host_sample_rate"], block=cell["host_block_size"], lanes=lanes):
                self.repinned(_json(record))
                cell["missed"] += 1
                with self.assertRaisesRegex(ValueError, "delivery count"):
                    self.repinned(_json(record))

    def test_counts_shared_callbacks_and_clips_exact_last_submission(self):
        for rate in (44_100, 48_000, 96_000):
            for frames in (32, 64, 128):
                if (rate, frames) != (44_100, 128):
                    self.assertEqual(_failed_submission_window(rate, frames, 1081), (1081, 1))
                    self.assertEqual(_failed_submission_window(rate, frames, 112500), (112500, 0))
        for callbacks, result in ((0, (0, 1)), (1, (1, 1)), (5, (5, 2)),
                                  (6, (7, 1)), (103359, (112500, 0))):
            self.assertEqual(_failed_submission_window(44_100, 128, callbacks), result)

    def test_only_inflight_work_can_fail_after_the_first_error(self):
        for missed, late, invalid, accepted in ((1, 8, 0, True), (1, 13, 0, False),
                                                (1, 0, 13, False), (13, 1, 0, False),
                                                (1, 4000, 0, False), (1000, 0, 0, False)):
            record = _record("lite")
            cell = record["cells"][5]
            cell.update(passed=False, paced_callbacks=1081, missed=missed, late=late,
                        invalid=invalid, delivery_us=[[14276, 4324]],
                        summary=dict(quanta=4324, worst_us=14276, p95_us=14276, p99_us=14276))
            with self.subTest(missed=missed, late=late, invalid=invalid):
                if accepted:
                    self.repinned(_json(record))
                else:
                    self.assert_rejected(*self.inputs(_json(record)), "bounds")

    def test_missing_and_invalid_deliveries_share_the_inflight_slots(self):
        # The same returned quantum may be both invalid and late.
        for n, missed, invalid, late, ok in (
                (4312, 13, 12, 0, False), (4312, 12, 1, 0, False),
                (4312, 13, 0, 0, True), (4324, 1, 12, 12, True)):
            record = _record("lite")
            cell = record["cells"][5]
            cell.update(passed=False, paced_callbacks=1081, missed=missed, late=late,
                        invalid=invalid, delivery_us=[[14276, n]],
                        summary=dict(quanta=n, worst_us=14276, p95_us=14276, p99_us=14276))
            with self.subTest(n=n, missed=missed, invalid=invalid, late=late):
                if ok:
                    self.repinned(_json(record))
                else:
                    self.assert_rejected(*self.inputs(_json(record)), "bounds")

    def test_partial_first_callback_keeps_warmup_in_silent_lanes(self):
        for index, n, callbacks, missed, invalid in (
                (5, 3, 0, 4, 9), (5, 3, 0, 10, 0), (7, 0, 1, 4, 0)):
            record = _record("lite")
            cell = record["cells"][index]
            worst = 5 if n else 0
            cell.update(passed=False, paced_callbacks=callbacks, missed=missed, invalid=invalid,
                        delivery_us=[[5, n]] if n else [],
                        summary=dict(quanta=n, worst_us=worst, p95_us=worst, p99_us=worst))
            self.repinned(_json(record))

    def test_undelivered_warmup_can_still_be_in_flight(self):
        record = _record("lite")
        cell = next(cell for cell in record["cells"]
                    if cell["host_sample_rate"] == 48_000 and cell["instances"] == 1)
        cell.update(passed=False, paced_callbacks=1, missed=3, delivery_us=[[5, 1]],
                    summary=dict(quanta=1, worst_us=5, p95_us=5, p99_us=5))
        self.repinned(_json(record))
        cell["missed"] = 5
        self.assert_rejected(*self.inputs(_json(record)), "bounds")

    def test_44100_terminal_example_cannot_report_three_submissions(self):
        record = _record("lite")
        cell = next(cell for cell in record["cells"]
                    if cell["host_sample_rate"] == 44_100 and
                    cell["host_block_size"] == 128 and cell["instances"] == 1)
        cell.update(passed=False, paced_callbacks=1, missed=1, delivery_us=[[5, 2]],
                    summary=dict(quanta=2, worst_us=5, p95_us=5, p99_us=5))
        self.assert_rejected(*self.inputs(_json(record)), "delivery count")

    def test_early_refusal_is_not_counted_and_warmup_only_is_preserved(self):
        for index, original in enumerate(_record("lite")["cells"]):
            record = _record("lite")
            cell = record["cells"][index]
            lanes = cell["instances"]
            cell.update(passed=False, paced_callbacks=0, missed=0, invalid=1,
                        delivery_us=[],
                        summary=dict(quanta=0, worst_us=0, p95_us=0, p99_us=0))
            with self.subTest(rate=cell["host_sample_rate"], block=cell["host_block_size"], lanes=lanes):
                self.repinned(_json(record))

            cell.update(missed=0, invalid=375 * lanes + 1)
            with self.assertRaisesRegex(ValueError, "counters exceed"):
                self.repinned(_json(record))

    def test_held_tiers_are_checked_even_when_neither_can_be_emitted(self):
        for all_failed in (False, True):
            records, manifest = _manifest()
            other_records, other = _manifest()
            records.clear()
            for entry, tier in zip(manifest["records"], ("lite", "full")):
                record = _record(tier)
                record["machine"].update(hardware_model="MacBookPro18,4", macos_build="26C62")
                if all_failed:
                    for cell in record["cells"]:
                        _fail(cell, invalid=1)
                name = f"MacBookPro18,4-26C62-{tier}.json"
                records[name] = _json(record)
                entry.update(filename=name, sha256=hashlib.sha256(records[name]).hexdigest())
            pins = {name: hashlib.sha256(raw).hexdigest() for name, raw in records.items()}
            self.assert_rejected(manifest, pins, records, "no eligible timing approvals")
            records.update(other_records)
            pins.update({name: hashlib.sha256(raw).hexdigest() for name, raw in other_records.items()})
            manifest["records"].extend(other["records"])
            data = _json(manifest)
            header = measured_header(data, pins, records, SDK, PROVIDER)
            linked = timing_link_blob(data, records, SDK, PROVIDER, "a" * 64,
                                      hashlib.sha256(data).hexdigest(), b"id")
            for output in (header, linked):
                self.assertNotIn(b"MacBookPro18,4-26C62-", output)
                self.assertIn(LITE.encode(), output)
                self.assertIn(FULL.encode(), output)
            self.assertEqual(struct.unpack_from("<I", linked, 36)[0], 2)
            for entry in manifest["records"][:2]:
                for i in range(9):
                    self.exclude(entry, i)
                excluded = _json(manifest)
                self.assertEqual(self.generate(excluded, pins, records), header)
                held = timing_link_blob(excluded, records, SDK, PROVIDER, "a" * 64,
                                        hashlib.sha256(excluded).hexdigest(), b"id")
                self.assertEqual(timing_link_checksum(held), timing_link_checksum(linked))
                self.exclude(entry, 0, "0" * 64)
                self.assert_rejected(manifest, pins, records, "worker_unavailable_sha256")
                self.exclude(entry, 0)
                name = entry["filename"]
                original = records[name]
                broken = json.loads(original)
                broken["cells"].pop()
                records[name] = _json(broken)
                entry["sha256"] = pins[name] = hashlib.sha256(records[name]).hexdigest()
                self.assert_rejected(manifest, pins, records, "12 cells|exactly 12")
                records[name] = original
                entry["sha256"] = pins[name] = hashlib.sha256(original).hexdigest()

    def test_malformed_failed_observations(self):
        for change, reason in (
            (dict(passed=0), "passed"), (dict(passed="false"), "passed"),
            (dict(missed=0), "passed"), (dict(missed=True), "integer"),
            (dict(late=1 << 63), "integer"), (dict(paced_callbacks=True), "integer"),
            (dict(late=-1), "integer"), (dict(invalid=1.5), "integer"),
            (dict(paced_callbacks=0), "delivery count"), (dict(paced_callbacks=401), "delivery count"),
            (dict(paced_callbacks=1), "delivery count"), (dict(missed=101), "bounds"),
            (dict(late=401), "bounds"), (dict(invalid=401), "bounds"),
            (dict(delivery_us=[]), "summary"),
            (dict(delivery_us=[[0, 400]]), "positive integer"),
            (dict(delivery_us=[[5, 1 << 32]]), "bin count"),
            (dict(delivery_us=[[5, 380], [5, 16], [31, 4]]), "strictly rising"),
            (dict(extra=1), "exactly"),
        ):
            record = _record("lite")
            cell = record["cells"][5]
            _fail(cell, missed=1)
            cell.update(change)
            with self.subTest(change=change):
                self.assert_rejected(*self.inputs(_json(record)), reason)
        for field in ("quanta", "p95_us", "p99_us", "worst_us"):
            record = _record("lite")
            cell = record["cells"][5]
            _fail(cell, late=8)
            cell["summary"][field] += 1
            with self.subTest(field=field):
                self.assert_rejected(*self.inputs(_json(record)), "summary")

    def test_failure_does_not_excuse_other_cells_or_excluded_worker_timings(self):
        record = _record("lite")
        _fail(record["cells"][7], invalid=1)
        for index in (0, 5):  # Active shape and excluded shape.
            broken = json.loads(_json(record))
            broken["cells"][index]["paced_callbacks"] = 9999
            with self.subTest(index=index):
                self.assert_rejected(*self.inputs(_json(broken)), "insufficient paced callbacks")
            cell = broken["cells"][index]
            cell["paced_callbacks"] = 10_000
            cell["delivery_us"][0][1] -= 1
            cell["summary"]["quanta"] -= 1
            with self.subTest(index=index):
                self.assert_rejected(*self.inputs(_json(broken)), "insufficient delivery")
        for lane in ("single", "four"):
            for field in ("submission_allowance_ns", "shortest_outer_gap_ns"):
                manifest, pins, records = self.inputs(_json(record))
                manifest["records"][0]["timings"][4][lane][field] = 0
                with self.subTest(lane=lane, field=field):
                    self.assert_rejected(manifest, pins, records, "positive integer")
        manifest, pins, records = self.inputs(_json(record))
        timings = manifest["records"][0]["timings"]
        timings[4]["single"]["submission_allowance_ns"] += 1
        self.assert_rejected(manifest, pins, records, "common")
        timings.pop(4)
        self.assert_rejected(manifest, pins, records, "exactly 9")

    def test_passing_observations_have_exact_per_stream_callback_counts(self):
        for index, original in enumerate(_record("lite")["cells"]):
            for callbacks in (10_000, original["paced_callbacks"] - 1, original["paced_callbacks"] + 1):
                record = _record("lite")
                record["cells"][index]["paced_callbacks"] = callbacks
                with self.subTest(index=index, callbacks=callbacks):
                    self.assert_rejected(*self.inputs(_json(record)), "paced callback count")
            if original["instances"] == 4:
                record = _record("lite")
                cell = record["cells"][index]
                cell["delivery_us"][0][1] += 1
                cell["summary"]["quanta"] += 1
                with self.subTest(index=index):
                    self.assert_rejected(*self.inputs(_json(record)), "not divisible")

    def test_passing_longer_run_tracks_converter_phase(self):
        record = _record("lite")
        cell = next(c for c in record["cells"] if c["host_sample_rate"] == 44_100
                    and c["instances"] == 1)
        # 160 more model quanta consume precisely 147 host callbacks.
        cell["delivery_us"][0][1] += 160
        cell["summary"]["quanta"] += 160
        cell["paced_callbacks"] += 147
        self.repinned(_json(record))

    def test_cell_set_and_pass_criteria(self):
        for key, value, reason in (
            ("host_sample_rate", 88_200, "noncanonical cell"),
            ("host_block_size", 256, "noncanonical cell"),
            ("instances", 1, "noncanonical cell"),
            ("paced_callbacks", 9_999, "insufficient paced callbacks"),
            ("passed", False, "passed must be true"),
            ("missed", 1, "failed cell"), ("late", 1, "failed cell"), ("invalid", 1, "failed cell"),
        ):
            record = _record("lite")
            record["cells"][0][key] = value
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, reason):
                self.repinned(_json(record))
        record = _record("lite")
        removed = record["cells"].pop()
        with self.assertRaisesRegex(ValueError, "exactly 12"):
            self.repinned(_json(record))
        record["cells"].append(record["cells"][0])
        with self.assertRaisesRegex(ValueError, "noncanonical cell"):
            self.repinned(_json(record))
        record["cells"][-1] = removed
        self.assertEqual(self.repinned(_json(record)), self.generate())

    def test_quanta_floor_scales_with_lane_count(self):
        for index in (0, 3):  # Four streams and one stream.
            record = _record("lite")
            cell = record["cells"][index]
            total = cell["instances"] * 112_500
            for count in (total - 1, total):
                cell["delivery_us"] = [[5, count]]
                cell["summary"] = dict(quanta=count, worst_us=5, p95_us=5, p99_us=5)
                with self.subTest(lanes=cell["instances"], count=count):
                    if count == total:
                        self.repinned(_json(record))
                    else:
                        with self.assertRaisesRegex(ValueError, "insufficient delivery"):
                            self.repinned(_json(record))

    def test_histogram_order_and_independent_percentiles(self):
        record = _record("lite")
        cell = record["cells"][0]
        # Exactly 95% through 5 us, 99% through 7 us and a separate tail.
        samples = [[5, 427_500], [7, 18_000], [9, 4_500]]
        cell["delivery_us"] = samples
        cell["summary"] = dict(quanta=450_000, p95_us=5, p99_us=7, worst_us=9)
        self.repinned(_json(record))
        for key, wrong in (("quanta", 450_001), ("worst_us", 7), ("p95_us", 7), ("p99_us", 5)):
            original = cell["summary"][key]
            cell["summary"][key] = wrong
            reason = "delivery summary" if key in ("quanta", "worst_us") else key[:3] + " summary"
            with self.subTest(field=key), self.assertRaisesRegex(ValueError, reason):
                self.repinned(_json(record))
            cell["summary"][key] = original
        for bad, reason in (([], "empty delivery"), ([[5]], "histogram pair"),
                            ([[5, 400_000], [5, 27_500], *samples[1:]], "strictly rising"),
                            ([samples[1], samples[0], samples[2]], "strictly rising")):
            cell["delivery_us"] = bad
            with self.subTest(histogram=bad), self.assertRaisesRegex(ValueError, reason):
                self.repinned(_json(record))

    def test_release_labels_and_record_identity(self):
        for key, wrong in (("sdk_version", "1.321.0"), ("provider_build", "other.1")):
            manifest = json.loads(self.manifest)
            manifest[key] = wrong
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, "release pins"):
                self.generate(_json(manifest))
        for section, field, value, reason in (
            ("sdk", "modified", True, "modified must be false"),
            ("sdk", "a2_program_sha256", "0" * 64, "empty program digest"),
            ("machine", "hardware_model", "Mac9,6", "machine identity"),
            ("machine", "macos_build", "25A101", "machine identity"),
            ("gpu", "native_device_id", 1235, "mismatched GPU device"),
            ("model", "kind", "full", "tier does not match"),
            ("model", "sample_rate", 44_100, "noncanonical model"),
            ("model", "block_size", 64, "noncanonical model"),
            ("model", "slots", 2, "noncanonical model"),
        ):
            record = _record("lite")
            record[section][field] = value
            with self.subTest(field=field), self.assertRaisesRegex(ValueError, reason):
                self.repinned(_json(record))

    def test_same_tier_program_must_agree_across_targets(self):
        for divergent in (False, True):
            records = dict(self.records)
            manifest = json.loads(self.manifest)
            for entry in list(manifest["records"]):
                record = json.loads(self.records[entry["filename"]])
                record["machine"]["hardware_model"] = "Mac9,6"
                if divergent and entry["filename"] == LITE:
                    record["sdk"]["a2_program_sha256"] = "d" * 64
                name = entry["filename"].replace(MODEL, "Mac9,6")
                records[name] = _json(record)
                manifest["records"].append(dict(entry, filename=name,
                                                sha256=hashlib.sha256(records[name]).hexdigest()))
            pins = {name: hashlib.sha256(raw).hexdigest() for name, raw in records.items()}
            if divergent:
                with self.assertRaisesRegex(ValueError, "disagree on the A2 program"):
                    self.generate(_json(manifest), pins, records)
            else:
                self.assertIn(b"Mac9,6", self.generate(_json(manifest), pins, records))

    def test_rejects_duplicate_members_and_invalid_measurement_time(self):
        # Both copies have the same value so accepting the last key is observable.
        with self.assertRaisesRegex(ValueError, "duplicate JSON key: sdk_version"):
            self.generate(b'{"sdk_version":' + _json(SDK) + b',' + self.manifest[1:])
        with self.assertRaisesRegex(ValueError, "duplicate JSON key: synthetic"):
            self.repinned(b'{"synthetic":false,' + self.records[LITE][1:])
        for timestamp, reason in (("wrong", "ISO-8601"), ("2026-12-27T12:34:56", "timezone")):
            with self.subTest(timestamp=timestamp), self.assertRaisesRegex(ValueError, reason):
                self.repinned(_json(dict(_record("lite"), measured_at=timestamp)))

    def test_registry_id_changes_at_restart_but_stable_device_identity_is_required(self):
        # An unlisted target reaches the cross-tier check independently of the
        # per-record reviewed GPU identity policy.
        manifest = json.loads(self.manifest)
        records = {}
        pins = {}
        for entry in manifest["records"]:
            record = json.loads(self.records[entry["filename"]])
            record["machine"]["hardware_model"] = "Mac9,6"
            entry["filename"] = entry["filename"].replace(MODEL, "Mac9,6")
            raw = _json(record)
            entry["sha256"] = pins[entry["filename"]] = hashlib.sha256(raw).hexdigest()
            records[entry["filename"]] = raw
        full = FULL.replace(MODEL, "Mac9,6")

        def compare(**changes):
            changed_manifest = copy.deepcopy(manifest)
            record = json.loads(records[full])
            record["gpu"].update(changes)
            raw = _json(record)
            digest = hashlib.sha256(raw).hexdigest()
            next(entry for entry in changed_manifest["records"] if entry["filename"] == full)["sha256"] = digest
            return self.generate(_json(changed_manifest), {**pins, full: digest}, {**records, full: raw})

        # The original digest still covers the complete record including the registry ID.
        self.assertNotEqual(compare(registry_id="456"), self.generate(_json(manifest), pins, records))
        for changes in (dict(name="Other GPU"), dict(vendor_id=123),
                        dict(device_id=1, native_device_id=1)):
            with self.subTest(changes=changes), self.assertRaisesRegex(ValueError, "records disagree on the target GPU"):
                compare(**changes)
        with self.assertRaisesRegex(ValueError, "native_authenticated"):
            compare(native_authenticated=False)

    def test_reviewed_target_requires_its_reviewed_gpu_identity(self):
        # M5 filenames and machine fields are not enough. Another GPU, vendor or
        # device must be refused by both the table and the linked record.
        for changes in (dict(name="Apple M3 Ultra"), dict(vendor_id=0x10DE),
                        dict(device_id=1, native_device_id=1), dict(device_id=0x106B, native_device_id=0x106B)):
            record = json.loads(self.records[FULL])
            record["gpu"].update(changes)
            manifest, pins, records = self.inputs(_json(record), FULL)
            data = _json(manifest)
            with self.subTest(changes=changes):
                with self.assertRaisesRegex(ValueError, "reviewed target GPU Apple M5 Max"):
                    self.generate(data, pins, records)
                with self.assertRaisesRegex(ValueError, "reviewed target GPU Apple M5 Max"):
                    timing_link_blob(data, records, SDK, PROVIDER, "a" * 64,
                                     hashlib.sha256(data).hexdigest(), b"id")

    def test_emits_sorted_records_cells_and_timings_deterministically(self):
        first = self.generate()
        permuted = json.loads(self.manifest)
        for index, entry in enumerate(permuted["records"]):
            rows = entry["timings"]
            entry["timings"] = rows[::-1] if index == 0 else rows[3:] + rows[:3]
        permuted["records"].reverse()
        second = self.generate(_json(permuted))
        self.assertEqual(first, second)
        text = first.decode("utf-8")
        self.assertIn('#include "A2TimingSelection.hpp"', text)
        self.assertIn("a2MeasuredTimingApprovals", text)
        self.assertLess(text.index(FULL), text.index(LITE))
        self.assertEqual(text.count("{44100, 32, 4, 9, 112500, 450000, true}"), 2)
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
        # A single stream can reach the exact uint32 bin boundary without
        # introducing a fractional delivery count on another lane.
        cell = next(c for c in record["cells"] if c["host_sample_rate"] == 48_000
                    and c["instances"] == 1)
        for count in ((1 << 32) - 1, 1 << 32):
            cell["paced_callbacks"] = count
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
        manifest["records"][0]["filename"] = "Mac17,7-26C62-LITE.json"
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
        self.assert_rejected(manifest, pins, records, "both lite and full")

    def test_cross_target_revision_mismatch_is_rejected_by_both_outputs(self):
        records = dict(self.records)
        manifest = json.loads(self.manifest)
        for entry in list(manifest["records"]):
            record = json.loads(self.records[entry["filename"]])
            record["machine"]["hardware_model"] = "Mac9,6"
            if entry["filename"] == LITE:
                record["sdk"]["revision"] = "d" * 40
            name = entry["filename"].replace(MODEL, "Mac9,6")
            records[name] = _json(record)
            manifest["records"].append(dict(entry, filename=name,
                                             sha256=hashlib.sha256(records[name]).hexdigest()))
        pins = {name: hashlib.sha256(raw).hexdigest() for name, raw in records.items()}
        self.assert_rejected(manifest, pins, records, "disagree on SDK or Dawn revision")

    def test_runtime_outputs_require_a_strict_worker_window(self):
        closed = json.loads(self.manifest)
        for entry in closed["records"]:
            for timing in entry["timings"]:
                timing["single"]["shortest_outer_gap_ns"] = 100
                timing["four"]["shortest_outer_gap_ns"] = 100
        self.assert_rejected(closed, self.pins, self.records, "no selectable timing window")

        # For the 48 kHz / 128-frame shape, 4,002 ns is exactly one integer
        # above the strict-window floor and must remain selectable.
        boundary = json.loads(self.manifest)
        for entry in boundary["records"]:
            for timing in entry["timings"]:
                timing["single"]["shortest_outer_gap_ns"] = 100
                timing["four"]["shortest_outer_gap_ns"] = 100
            selected = next(row for row in entry["timings"]
                            if (row["sample_rate"], row["block_frames"]) == (48_000, 128))
            selected["single"]["shortest_outer_gap_ns"] = 4_002
            selected["four"]["shortest_outer_gap_ns"] = 4_002
        data = _json(boundary)
        self.generate(data)
        timing_link_blob(data, self.records, SDK, PROVIDER, "a" * 64,
                         hashlib.sha256(data).hexdigest(), b"id")


if __name__ == "__main__":
    unittest.main()
