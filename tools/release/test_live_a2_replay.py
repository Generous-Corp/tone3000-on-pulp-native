"""Synthetic 0.0.5 receipt intake, with the real pinned producer and raw pacing guard."""
import hashlib
import json
import os
from pathlib import Path
import struct
import unittest
from unittest import mock

import live_a2_replay as replay
import test_verify_live_host_receipt as fixtures
import verify_live_host_receipt as gate


def check_stored_raw_name(test, path, index):
    """Keep the canonical reference and all pins fixed. Change only the stored basename."""
    for spelling in ("RAW.JSON", "Raw.json"):
        alias = path.with_name(spelling)
        path.rename(alias)
        try:
            if not path.exists():
                test.skipTest("case-sensitive filesystem refuses the alias at lookup")
            test.assertTrue(path.samefile(alias))
            test.assertIn(spelling, os.listdir(path.parent))
            original = os.fdopen
            entry = alias.stat()

            def before_read(fd, *args, **kwargs):
                if os.path.samestat(os.fstat(fd), entry):
                    test.fail("wrong-case raw lane reached the byte reader")
                return original(fd, *args, **kwargs)

            with test.subTest(lane=index, stored=spelling), mock.patch.object(os, "fdopen", before_read):
                with test.assertRaisesRegex(ValueError, f"cannot read stable raw lane {index} bytes"):
                    test.check()
        finally:
            alias.rename(path)


class Replay(unittest.TestCase):
    def setUp(self):
        f = self.sample = fixtures.LiveReceipt()
        self.addCleanup(f.doCleanups)
        f.setUp()
        f.select_successor()
        gate.INSTALLED["VST3"] = f.root / "v005" / f.bundle.name
        f.manifests = {fmt: f.inventory(fmt, version="0.0.5") for fmt in gate.HOSTS}
        self.item, = f.collection("A2Lite", cells=[("VST3", 48000, 128, 1)], version="0.0.5")
        self.receipt = json.loads(Path(self.item["receipt"]).read_bytes())

        # The existing installer fixture uses a generated NAM and WAV. Bind just
        # these three reference constants after the production source pin check.
        load = self.original_load = replay.load_producer

        def synthetic_assets(reader):
            module = load(reader)
            module.INPUT_SHA = gate.PINNED_FIXTURE_SHA256
            module.MODEL_SHA = gate.A2_MODEL_SHA256
            module.MODEL_IDS = gate.A2_MODEL_IDS
            return module

        patch = mock.patch.object(replay, "load_producer", synthetic_assets)
        patch.start()
        self.addCleanup(patch.stop)
        self.prepare(synthetic_assets(gate.read_regular_file))

    def write(self, name, data):
        path = self.sample.root / (name + ".json")
        return {"path": str(path), "sha256": fixtures.save(path, data)}

    def audio(self, name, value):
        path = self.sample.root / (name + ".f32le")
        path.write_bytes(struct.pack("<f", value) * (512 * 128 * 2))
        return str(path), fixtures.digest(path)

    def prepare(self, producer):
        receipt = self.receipt
        source_path, source_hash = self.audio("input", .1)
        output_path, output_hash = self.audio("output", .2)
        audio = dict(schema="tone3000.raw-live-audio.v1", encoding="f32le-interleaved-stereo",
                     lanes=[dict(index=0, input_path=source_path, input_sha256=source_hash,
                                 output_path=output_path, output_sha256=output_hash)],
                     mix_path=output_path, mix_sha256=output_hash)
        receipt["rendered_output_sha256"] = output_hash
        lane, = receipt["a2_lane_evidence"]
        status = gate.a2_status(544, 768)
        receipt["gpu_status_message"] = status
        lane.update(excitation_sha256=source_hash, output_sha256=output_hash, gpu_blocks=544, gpu_status=status)
        binding, = receipt["a2_instance_bindings"]
        loaded = receipt["loaded_module_identity"]
        observed = dict(schema="tone3000.raw-live-cell.v1", process_id=loaded["process_id"],
                        module_path=loaded["module_path"], cell={k: receipt[k] for k in producer.CELL_FIELDS},
                        lanes=[{k: (lane | binding)[k] for k in producer.LANE_FIELDS}])
        epoch = 10_000_000_000
        cycles, rows = [], []
        for i in range(512):
            scheduled = epoch + i * 128 * 1_000_000_000 // 48000
            start = scheduled + 1000
            member = dict(lane_index=0, instance_id=101, local_callback_index=i,
                          observed_start_ns=start, observed_end_ns=start + 10000, steady_sample=i * 128)
            cycles.append(dict(index=i, cycle_id=str(i), planned_start_ns=scheduled, members=[member]))
            before = dict(gpu_blocks=32+i, fallback_blocks=0, dropouts=0, protected_cpu_blocks=0,
                          live=True, protected_audio=False)
            rows.append(dict(monotonic_start_ns=start, monotonic_end_ns=start + 10000, local_callback_index=i,
                             outer_cycle_ns=0, start_mach_ticks=0, end_mach_ticks=0, host_time_ns=start,
                             host_time_valid=True, position_samples=i * 128, position_valid=True,
                             steady_sample=i * 128, steady_sample_valid=True, timing_discontinuity=False,
                             rig_generation=77, frames=128, sample_rate=48000, realtime=True, discontinuity=False,
                             sample_rate_bits=struct.unpack("<Q", struct.pack("<d", 48000))[0],
                             before=before, after=dict(before, gpu_blocks=33+i)))
        self.raw = dict(schema="tone3000.raw-a2-capture.v1", process_id=loaded["process_id"], instance_id=101,
                        rig_generation=77, single_rig=True, selected_child_index=0, model_id=binding["model_id"],
                        model_sha256=receipt["model_sha256"], calibration_id=receipt["a2_calibration_record"],
                        worker_mode="realtime", added_latency_samples=768, reported_pdc_samples=768,
                        earliest_ns=1, clock_domain="cxx_steady_clock_ns", schedule_valid=False,
                        sample_rate=48000, block_size=128, target_count=512, callback_count=512, callbacks=rows)
        schedule = dict(schema="tone3000.host-schedule.v1", source_kind="reaper_engine",
                        clock_domain="cxx_steady_clock_ns", process_id=loaded["process_id"],
                        module_path=loaded["module_path"], a2_session_id=receipt["a2_session_id"],
                        host="reaper", format="VST3", sample_rate=48000, block_size=128, callback_count=512,
                        monotonic_epoch_ns=epoch, cycles=cycles)
        trace = dict(schedule, schema="tone3000.host-dispatch-trace.v1", source_capture_id="test")
        source = self.write("source", trace)
        schedule["source_artifact_sha256"] = source["sha256"]
        self.manifest = dict(schema=replay.SCHEMA, producer_sha256=replay.PRODUCER_SHA256,
                             observed_cell=self.write("observed", observed), audio_map=self.write("audio", audio),
                             schedule=self.write("schedule", schedule), source_trace=source,
                             raw_lanes=[self.write("raw", self.raw)])
        receipt["a2_raw_lane_sha256"] = [self.manifest["raw_lanes"][0]["sha256"]]
        self.repin()
        capture = producer.produce(receipt, observed, [self.raw], schedule, trace, audio, source["sha256"], replay.TOOLS)
        Path(self.item["a2_capture"]).write_bytes(capture)
        self.item["a2_capture_sha256"] = hashlib.sha256(capture).hexdigest()

    def repin(self):
        ref = self.write("replay", self.manifest)
        self.item.update(a2_replay=ref["path"], a2_replay_sha256=ref["sha256"])
        self.receipt["a2_replay_sha256"] = ref["sha256"]
        self.item["receipt_sha256"] = fixtures.save(Path(self.item["receipt"]), self.receipt)

    def check(self):
        return gate.verify(self.sample.approved, self.item, a2_tier="A2Lite", evidence=self.sample.args)

    def test_clean_cli_and_single_read(self):
        args = [part for key, val in self.item.items() for part in ("--" + key.replace("_", "-"), val)]
        with mock.patch.object(gate, "read_json", wraps=gate.read_json) as reader:
            result = self.sample.cli("--release-version", "0.0.5", "--a2-tier", "A2Lite",
                                     *self.sample.calibration_args(), *args)
        self.assertEqual(result["a2_producer_sha256"], replay.PRODUCER_SHA256)
        self.assertEqual(result["a2_raw_lane_sha256"], self.receipt["a2_raw_lane_sha256"])
        self.assertEqual(result["a2_replay_sha256"], self.item["a2_replay_sha256"])
        for key in ("raw.json", "replay.json", Path(self.item["a2_capture"]).name):
            self.assertEqual(sum(call.args[0].name == key for call in reader.call_args_list), 1)

    def test_repinned_diagnostic_and_noncanonical_raw_names(self):
        ref = self.manifest["raw_lanes"][0]
        original = Path(ref["path"])
        for name in ("raw.failed.json", "raw.partial.json", "raw.json.partial",
                     "diagnostic.json", "raw.json.bak"):
            with self.subTest(name=name):
                path = original.with_name(name)
                path.write_bytes(original.read_bytes())
                self.assertEqual(fixtures.digest(path), ref["sha256"])
                ref["path"] = str(path)
                self.repin()
                with self.assertRaisesRegex(ValueError, r"raw lane 0 requires raw\.json"):
                    self.check()
        ref["path"] = str(original)
        self.repin()
        self.assertEqual(self.check()["a2_raw_lane_sha256"], [ref["sha256"]])

    def test_stored_raw_case_under_canonical_reference(self):
        check_stored_raw_name(self, Path(self.manifest["raw_lanes"][0]["path"]), 0)
        self.assertEqual(self.check()["a2_raw_lane_sha256"], self.receipt["a2_raw_lane_sha256"])

    def assert_cli_reason(self, reason, *, collection=False):
        if collection:
            ref = self.write("collection", [self.item] * len(gate.CELLS))
            args = ["--collection", ref["path"], "--collection-sha256", ref["sha256"]]
        else:
            args = [part for key, val in self.item.items() for part in ("--" + key.replace("_", "-"), val)]
        with self.assertRaises(SystemExit) as failure:
            self.sample.cli("--release-version", "0.0.5", "--a2-tier", "A2Lite",
                            *self.sample.calibration_args(), *args)
        self.assertEqual(str(failure.exception), "FAIL: " + reason)

    def test_missing_receipt_pin(self):
        del self.receipt["a2_raw_lane_sha256"]
        self.repin()
        with self.assertRaisesRegex(ValueError, "raw lane pins"):
            self.check()
        self.assert_cli_reason("missing or incomplete A2 raw lane pins")

    def test_missing_manifest_pin(self):
        del self.item["a2_replay_sha256"]
        with self.assertRaisesRegex(ValueError, "a2_replay"):
            self.check()

    def test_missing_raw_reference_pin(self):
        del self.manifest["raw_lanes"][0]["sha256"]
        self.repin()
        with self.assertRaisesRegex(ValueError, "raw lane 0"):
            self.check()

    def test_changed_audio_map(self):
        Path(self.manifest["audio_map"]["path"]).write_bytes(b"{}")
        with self.assertRaisesRegex(ValueError, "SHA-256 mismatch"):
            self.check()

    def test_replay_receipt_pin_is_independent(self):
        self.receipt["a2_replay_sha256"] = "f" * 64
        self.item["receipt_sha256"] = fixtures.save(Path(self.item["receipt"]), self.receipt)
        with self.assertRaisesRegex(ValueError, "replay pin differs"):
            self.check()
        self.assert_cli_reason("A2 replay pin differs from receipt")

    def test_reused_raw_export_is_rejected_by_collection(self):
        with self.assertRaisesRegex(ValueError, "raw A2 lane export reused"):
            gate.verify_collection(self.sample.approved, [self.item] * len(gate.CELLS),
                                   a2_tier="A2Lite", evidence=self.sample.args)
        self.assert_cli_reason("raw A2 lane export reused across cells", collection=True)

    def test_changed_raw_bytes(self):
        path = Path(self.manifest["raw_lanes"][0]["path"])
        path.write_bytes(path.read_bytes() + b" ")
        with self.assertRaisesRegex(ValueError, "SHA-256 mismatch"):
            self.check()

    def test_independent_pins_must_agree(self):
        self.manifest["raw_lanes"][0]["sha256"] = "f" * 64
        self.repin()
        with self.assertRaisesRegex(ValueError, "raw lane 0 pin"):
            self.check()

    def test_repinned_callback_zero_burst_is_refused(self):
        for i, row in enumerate(self.raw["callbacks"]):
            if i:
                row["before"]["gpu_blocks"] = 544
            row["after"]["gpu_blocks"] = 544
        self.assert_bad_delivery()

    def test_repinned_double_then_zero_on_one_quantum_callbacks(self):
        first, second = self.raw["callbacks"][:2]
        first["after"]["gpu_blocks"] += 1
        second["before"]["gpu_blocks"] += 1
        self.assert_bad_delivery()

    def repin_raw(self):
        ref = self.write("raw", self.raw)
        self.manifest["raw_lanes"] = [ref]
        self.receipt["a2_raw_lane_sha256"] = [ref["sha256"]]
        self.repin()

    def test_quad_receipt_id_widths(self):
        item, = self.sample.collection("A2Lite", cells=[("Standalone", 48000, 64, 4)], version="0.0.5")
        receipt = json.loads(Path(item["receipt"]).read_bytes())
        maximum = (1 << 32) - 1
        for owner, processor, reason in ((maximum, maximum, None),
                                          (0, maximum, "loaded app process"),
                                          (-1, maximum, "loaded app process"),
                                          (maximum + 1, maximum, "loaded app process"),
                                          (maximum, maximum + 1, "distinct positive processor IDs")):
            with self.subTest(owner=owner, processor=processor):
                receipt["loaded_module_identity"]["process_id"] = owner
                for index, binding in enumerate(receipt["a2_instance_bindings"]):
                    binding.update(process_id=owner, processor_id=index + 1 if index < 3 else processor)
                if reason:
                    with self.assertRaisesRegex(ValueError, reason):
                        gate._verify_a2_receipt(receipt, "A2Lite", require_processor_ids=True)
                else:
                    gate._verify_a2_receipt(receipt, "A2Lite", require_processor_ids=True)

    def test_repinned_nonquad_timestamps(self):
        # These raw fields do not survive in a VST3 v1 capture. Verify their widths at intake.
        row = self.raw["callbacks"][17]
        for field, label in (("start_mach_ticks", "lane start mach ticks"),
                             ("end_mach_ticks", "lane end mach ticks"),
                             ("outer_cycle_ns", "outer observed entry")):
            for value in ((1 << 64) - 1, 1 << 64):
                with self.subTest(field=field, value=value):
                    row[field] = value
                    self.repin_raw()
                    if value < 1 << 64:
                        self.check()
                    else:
                        with self.assertRaisesRegex(ValueError, "invalid " + label):
                            self.check()
            row[field] = 0

    def test_raw_clock_overflow_is_rejected_before_ordering(self):
        for index, field, label in ((None, "earliest_ns", "capture arm time"),
                                    (0, "monotonic_start_ns", "first callback entry"),
                                    (17, "monotonic_start_ns", "actual start"),
                                    (17, "monotonic_end_ns", "actual end")):
            row = self.raw if index is None else self.raw["callbacks"][index]
            saved = row[field]
            with self.subTest(index=index, field=field):
                row[field] = 1 << 64
                self.repin_raw()
                with self.assertRaisesRegex(ValueError, "invalid " + label):
                    self.check()
            row[field] = saved

    def test_repinned_schedule_clock_widths(self):
        trace = json.loads(Path(self.manifest["source_trace"]["path"]).read_bytes())
        schedule = json.loads(Path(self.manifest["schedule"]["path"]).read_bytes())
        for key, label in (("monotonic_epoch_ns", "schedule epoch"), ("planned_start_ns", "planned start")):
            with self.subTest(key=key):
                for obj in (trace, schedule):
                    row = obj if key == "monotonic_epoch_ns" else obj["cycles"][17]
                    row[key] = 1 << 64
                source = self.write("source", trace)
                schedule["source_artifact_sha256"] = source["sha256"]
                self.manifest.update(source_trace=source, schedule=self.write("schedule", schedule))
                self.repin()
                with self.assertRaisesRegex(ValueError, "invalid " + label):
                    self.check()
                schedule["monotonic_epoch_ns"] = trace["monotonic_epoch_ns"] = 10_000_000_000

    def test_repinned_steady_sample_type(self):
        # Both bad values compare equal to the integers in the independent trace.
        for index, value in ((0, False), (17, float(17 * 128))):
            row = self.raw["callbacks"][index]
            original = row["steady_sample"]
            self.assertEqual(original, value)
            with self.subTest(index=index):
                row["steady_sample"] = value
                self.repin_raw()
                with self.assertRaisesRegex(ValueError, "invalid raw steady_sample"):
                    self.check()
                row["steady_sample"] = original
                self.repin_raw()
                self.check()

    def test_repinned_native_callback_fields(self):
        # Block stores signed host time and position, even when marked unavailable.
        # Neither field is copied into v1, so the old capture pin stays valid.
        row = self.raw["callbacks"][17]
        for field, valid in (("host_time_ns", True), ("position_samples", True), ("position_samples", False)):
            row["position_valid"] = valid
            for value in (-(1 << 63), (1 << 63) - 1, -(1 << 63) - 1, 1 << 63, False, 1.0):
                with self.subTest(field=field, valid=valid, value=value):
                    row[field] = value
                    self.repin_raw()
                    if type(value) is int and -(1 << 63) <= value < 1 << 63:
                        self.check()
                    else:
                        with self.assertRaisesRegex(ValueError, "invalid raw " + field):
                            self.check()
            row[field] = 0

    def test_repinned_native_rig_generation(self):
        for generation in (1, (1 << 64) - 1, 0, 1 << 64, True, 1.0):
            with self.subTest(generation=generation):
                self.raw["rig_generation"] = generation
                for row in self.raw["callbacks"]:
                    row["rig_generation"] = generation
                self.repin_raw()
                if type(generation) is int and 0 < generation < 1 << 64:
                    self.check()
                else:
                    with self.assertRaisesRegex(ValueError, "invalid rig generation"):
                        self.check()

    def test_native_exporter_ids(self):
        producer = replay.load_producer(gate.read_regular_file)
        observed = json.loads(Path(self.manifest["observed_cell"]["path"]).read_bytes())
        cycles = json.loads(Path(self.manifest["schedule"]["path"]).read_bytes())["cycles"]

        def validate():
            return producer.validate_raw([self.raw], observed["cell"], observed, observed["lanes"], cycles)

        for field, label in (("process_id", "process ID"), ("instance_id", "instance ID")):
            for value in (1, (1 << 63) - 1, 0, -1, 1 << 63, True, 1.0):
                with self.subTest(field=field, value=value):
                    self.raw[field] = value
                    if field == "process_id":
                        observed[field] = value
                    else:
                        for cycle in cycles:
                            cycle["members"][0][field] = value
                    if type(value) is int and 0 < value < 1 << 63:
                        self.assertEqual(len(validate()), 1)
                    else:
                        with self.assertRaisesRegex(ValueError, "invalid " + label):
                            validate()
            if field == "process_id":
                self.raw[field] = observed[field] = 1

    def assert_bad_delivery(self):
        pattern = "GPU delivery violates per-callback pacing"
        self.repin_raw()
        with self.assertRaisesRegex(ValueError, pattern):
            self.check()
        # Exercise the same collection entry point used by publication.
        with self.assertRaisesRegex(ValueError, pattern):
            gate.verify_collection(self.sample.approved, [self.item] * len(gate.CELLS),
                                   a2_tier="A2Lite", evidence=self.sample.args)

    def test_repinned_v1_bytes_must_match_replay(self):
        path = Path(self.item["a2_capture"])
        path.write_bytes(path.read_bytes() + b" ")
        self.item["a2_capture_sha256"] = fixtures.digest(path)
        with self.assertRaisesRegex(ValueError, "replay differs"):
            self.check()
        self.assert_cli_reason("A2 producer replay differs from the pinned capture bytes")

    def test_manifest_cannot_choose_producer(self):
        self.manifest["producer_sha256"] = "f" * 64
        self.repin()
        with self.assertRaisesRegex(ValueError, "unreviewed A2 producer"):
            self.check()

    def test_local_producer_must_match_checked_pin(self):
        with self.assertRaisesRegex(ValueError, "producer SHA-256 mismatch"):
            replay.load_producer(lambda path, entry: path.read_bytes() + b"\n")

    def test_manifest_digest_is_checked_on_actual_bytes(self):
        path = Path(self.item["a2_replay"])
        path.write_bytes(path.read_bytes() + b" ")
        with self.assertRaisesRegex(ValueError, "SHA-256 mismatch for A2 replay"):
            self.check()

    def test_parent_link_and_dotdot_refused_for_raw_and_nested_audio(self):
        root = self.sample.root
        alias = root / "alias"
        alias.symlink_to(root, target_is_directory=True)
        child = root / "child"
        child.mkdir()
        raw = self.manifest["raw_lanes"][0]
        original = Path(raw["path"])
        audio = json.loads(Path(self.manifest["audio_map"]["path"]).read_bytes())
        for parent in (alias, child / ".."):
            with self.subTest(parent=parent.name, role="raw"):
                raw["path"] = str(parent / original.name)
                self.repin()
                with self.assertRaisesRegex(ValueError, "physical raw lane 0"):
                    self.check()
                raw["path"] = str(original)
            for obj, key in ((audio["lanes"][0], "input_path"), (audio, "mix_path")):
                with self.subTest(parent=parent.name, role=key):
                    old = obj[key]
                    obj[key] = str(parent / Path(old).name)
                    self.manifest["audio_map"] = self.write("audio", audio)
                    self.repin()
                    with self.assertRaisesRegex(ValueError, "physical"):
                        self.check()
                    obj[key] = old
                    self.manifest["audio_map"] = self.write("audio", audio)

    def test_oversize_rejected_before_read_even_if_repinned(self):
        path = Path(self.manifest["raw_lanes"][0]["path"])
        path.write_bytes(path.read_bytes() + b" " * (8 * 1024 * 1024))
        pin = fixtures.digest(path)
        self.manifest["raw_lanes"][0]["sha256"] = pin
        self.receipt["a2_raw_lane_sha256"] = [pin]
        self.repin()
        with mock.patch.object(gate, "read_regular_file", wraps=gate.read_regular_file) as reader:
            with self.assertRaisesRegex(ValueError, "raw lane 0 exceeds size limit"):
                self.check()
        self.assertNotIn(path, [call.args[0] for call in reader.call_args_list])

    def test_pcm_read_limited_by_window(self):
        audio = json.loads(Path(self.manifest["audio_map"]["path"]).read_bytes())
        path = Path(audio["lanes"][0]["input_path"])
        with path.open("ab") as stream:
            stream.write(b"extra")
        with self.assertRaisesRegex(ValueError, "lane 0 input audio exceeds size limit"):
            self.check()

    def test_live_media_limits_precede_read(self):
        import live_tiers
        self.assertEqual(live_tiers.MEDIA_LIMIT, 512 * 1024 * 1024)
        path = self.sample.root / "private-media"
        with path.open("wb") as stream:
            stream.truncate(512 * 1024 * 1024 + 1)
        evidence = dict(path=str(path), sha256="a" * 64)
        for kinds in (live_tiers.IMAGES, live_tiers.RECORDINGS):
            with self.subTest(kind=kinds[1]), mock.patch("os.fdopen", side_effect=AssertionError("read media")), \
                    self.assertRaisesRegex(ValueError, "^live media is too large or changed while reading$"):
                live_tiers._file(evidence, "sample", kinds)

    def test_host_plist_limit_precedes_read(self):
        f = self.sample
        host = self.receipt["host"]
        path = Path(f.manifests["VST3"]["hosts"][host]["path"]) / "Contents/Info.plist"
        with path.open("ab") as stream:
            stream.truncate(65537)
        with mock.patch("os.fdopen", side_effect=AssertionError("read host plist")), \
                self.assertRaisesRegex(ValueError, "^host Info.plist is too large or changed while reading$"):
            gate.check_host(f.manifests["VST3"], self.receipt, "VST3", release_version="0.0.5")

    def test_plugin_plist_boundary_after_bundle_fingerprinting(self):
        import plistlib
        bundle = gate.INSTALLED["VST3"]
        path = bundle / "Contents/Info.plist"
        info = plistlib.loads(path.read_bytes())
        xml = plistlib.dumps(info)
        manifest = self.sample.manifests["VST3"]
        approved = self.sample.approved
        for size in (65536, 65537):
            with self.subTest(size=size):
                data = xml.ljust(size)
                self.assertEqual(len(data), size)
                self.assertEqual(plistlib.loads(data), info)
                path.write_bytes(data)
                digest = gate.bundle_sha256(bundle)
                manifest["plugin"]["sha256"] = approved.bundle_sha256_by_format["VST3"] = digest
                self.receipt["plugin_bundle_sha256"] = digest
                self.receipt["loaded_module_identity"]["bundle_sha256"] = digest
                if size == 65536:
                    gate.check_installed(approved, manifest, self.receipt, "VST3")
                else:
                    with self.assertRaisesRegex(ValueError, r"^plug-in Info\.plist is too large or changed while reading$"):
                        gate.check_installed(approved, manifest, self.receipt, "VST3")

    def test_bundle_limit_precedes_payload_and_module_reads(self):
        bundle = self.sample.root / "private.app"
        bundle.mkdir()
        path = bundle / "binary"
        with path.open("wb") as stream:
            stream.truncate(512 * 1024 * 1024 + 1)
        for read in (lambda: gate.read_regular_file(path), lambda: gate.bundle_sha256(bundle)):
            with self.subTest(read=read), mock.patch("os.fdopen", side_effect=AssertionError("read executable")), \
                    self.assertRaisesRegex(ValueError, "^bundle file is too large or changed while reading$"):
                read()

    def test_bundle_payload_budget_spans_nested_siblings_before_read(self):
        import tone3000_bundle_hash as bundles
        root = self.sample.root / "budget.app"
        for name in ("first", "second", "third"):
            directory = root / name / "nested"
            directory.mkdir(parents=True)
            (directory / "binary").write_bytes(b"abcd")
        digest = gate.bundle_sha256(root)
        with mock.patch.object(bundles, "MAX_BUNDLE_BYTES", 12, create=True):
            self.assertEqual(gate.bundle_sha256(root), digest)
        for limit, reads in ((11, 2), (7, 1), (3, 0)):
            observer = mock.Mock()
            with self.subTest(limit=limit), mock.patch.object(bundles, "MAX_BUNDLE_BYTES", limit, create=True), \
                    mock.patch.object(bundles, "_read_regular_file_at", wraps=bundles._read_regular_file_at) as read:
                with self.assertRaisesRegex(ValueError, "^bundle payload exceeds size limit$"):
                    gate.bundle_sha256(root, observe=observer)
                self.assertEqual(read.call_count, reads)
                observer.assert_not_called()
        self.assertEqual(getattr(bundles, "MAX_BUNDLE_BYTES", None), 1 << 30)

    def test_bundle_budget_includes_link_target_bytes_and_repeated_files(self):
        import os
        import tone3000_bundle_hash as bundles
        root = self.sample.root / "budget.app"
        root.mkdir()
        (root / "binary").write_bytes(b"abcd")
        os.link(root / "binary", root / "again")
        (root / "link").symlink_to("binary")
        expected = gate.bundle_sha256(root)
        with mock.patch.object(bundles, "MAX_BUNDLE_BYTES", 14, create=True):
            self.assertEqual(gate.bundle_sha256(root), expected)
        with mock.patch.object(bundles, "MAX_BUNDLE_BYTES", 13, create=True), \
                self.assertRaisesRegex(ValueError, "^bundle payload exceeds size limit$"):
            gate.bundle_sha256(root)
        self.assertEqual(gate.bundle_sha256(root), expected)

    def test_no_unbounded_read_after_stat(self):
        import os
        path = self.sample.root / "bounded"
        path.write_bytes(b"abcd")
        original = os.fdopen
        limits = []

        def inspect(*args, **kwargs):
            stream = original(*args, **kwargs)
            read = stream.read

            def recorded(limit=-1):
                limits.append(limit)
                return read(limit)
            stream.read = recorded
            return stream

        with mock.patch.object(os, "fdopen", inspect):
            self.assertEqual(gate.read_regular_file(path), b"abcd")
        self.assertEqual(limits, [5])

    def test_private_filename_cannot_reach_cli_errors(self):
        canary = "private-canary-165"
        path = self.sample.root / canary / "raw.json"
        path.parent.mkdir()
        path.write_bytes(b"{}")
        self.manifest["raw_lanes"][0]["path"] = str(path)
        self.repin()
        args = [part for key, val in self.item.items() for part in ("--" + key.replace("_", "-"), val)]
        for expected in ("SHA-256 mismatch for raw lane 0", "physical raw lane 0"):
            with self.assertRaisesRegex(SystemExit, expected) as raised:
                self.sample.cli("--release-version", "0.0.5", "--a2-tier", "A2Lite",
                                *self.sample.calibration_args(), *args)
            self.assertNotIn(canary, str(raised.exception))
            if path.exists():
                path.unlink()

    def test_receipt_cli_never_echoes_nested_values(self):
        canary = "private-take-canary.wav"
        options = [part for key, val in self.item.items() for part in ("--" + key.replace("_", "-"), val)]
        collection = self.write("collection", [self.item] * len(gate.CELLS))
        for args in (options, ["--collection", collection["path"], "--collection-sha256", collection["sha256"]]):
            with self.subTest(mode=args[0]), mock.patch.object(
                    replay, "verify", side_effect=ValueError(canary)) as nested, \
                    self.assertRaisesRegex(SystemExit, "^FAIL: invalid or unavailable live evidence$"):
                self.sample.cli("--release-version", "0.0.5", "--a2-tier", "A2Lite",
                                *self.sample.calibration_args(), *args)
            nested.assert_called_once()

    def test_nam_limit_precedes_the_read(self):
        model = self.sample.a2_nam_path
        with model.open("ab") as stream:
            stream.truncate(gate.MAX_NAM_BYTES + 1)
        with mock.patch.object(gate, "read_regular_file", side_effect=AssertionError("opened NAM")) as read:
            with self.assertRaisesRegex(ValueError, "A2 NAM exceeds size limit"):
                gate.read_a2_nam(model, gate.A2_MODEL_SHA256)
        read.assert_not_called()

    def test_executes_only_already_checked_bytes(self):
        # The checked bytes deliberately differ from the importable source.
        checked = b"sentinel = 7102\n"
        with mock.patch.object(replay, "PRODUCER_SHA256", hashlib.sha256(checked).hexdigest()):
            module = self.original_load(lambda path, entry: checked)
        self.assertEqual(module.sentinel, 7102)


if __name__ == "__main__":
    unittest.main()
