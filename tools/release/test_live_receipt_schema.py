"""Unit tests for the standalone live-host receipt observation schemas."""
from datetime import datetime, timezone
import unittest

from live_receipt_schema import (
    A1_MODEL_SHA256,
    A1_PDC,
    PINNED_FIXTURE_SHA256,
    commit_value,
    path_name,
    validate_deadline_observation,
    validate_eligibility_observation,
    validate_gpu_status_observation,
    validate_grouped_observation,
    validate_path_observation,
    validate_required_observation,
    validate_a1_gpu_binding,
    observation_value,
)


class ReceiptSchema(unittest.TestCase):
    def setUp(self):
        self.provenance = {
            "pulp_sdk_archive_sha256": "a" * 64,
            "vellum_archive_sha256": "b" * 64,
        }

    def test_path_name_validates_string_inputs(self):
        self.assertEqual(path_name(" GPU "), "gpu")
        with self.assertRaises(ValueError):
            path_name("malicious")

    def test_source_commit_full_validation(self):
        for value in ("a" * 40, "b" * 64):
            self.assertEqual(commit_value(value, "commit"), value)
        for value in ("a" * 39, "a" * 41, "a" * 63, "a" * 65, "A" * 40, "a" * 40 + "x"):
            with self.subTest(value=value), self.assertRaises(ValueError):
                commit_value(value, "commit")

    def test_process_field_grammar(self):
        self.assertEqual(validate_required_observation("name=host pid=123", "plugin_process_identity", self.provenance), "name=host pid=123")
        for value in ("pid=123 pid=-1", "parent-pid=123", "pid=123 parent-pid=456", "pid=123 garbage"):
            with self.subTest(value=value), self.assertRaises(ValueError):
                validate_required_observation(value, "plugin_process_identity", self.provenance)
        for value in (
                "pid=123 status=failed", "pid=123 result=error", "pid=123 verified=false",
                "pid=123 error=failed", "pid=123 failure=true", "pid=123 failed=yes",
                "pid=123 exception=raised", "pid=123 Status=failed", "pid=123 Verified=false",
                "pid=123 error_message=failed", "pid=123 failure_reason=timeout",
                "pid=123 ExceptionType=raised", "pid=123 timeout_reason=expired"):
            with self.subTest(value=value), self.assertRaises(ValueError):
                validate_required_observation(value, "plugin_process_identity", self.provenance)

    def test_group_identity_schemes(self):
        for ids in (["1", "01", "left", "right"], ["1", "2", "3", "left"], ["1", "01", "3", "4"]):
            with self.subTest(ids=ids), self.assertRaises(ValueError):
                validate_grouped_observation({"membership": ids, "sequence": ids}, "grouped", 4)

    def test_identity_and_sdk_failure_fields(self):
        values = {
            "host_version_and_build": {"path": "x", "bundle_id": "x", "version": "1", "build": "1"},
            "plugin_format_and_path": {"format": "AU", "path": "x"},
            "loaded_module_identity": {"module_path": "x", "bundle_path": "x", "bundle_sha256": "a" * 64, "process_id": 1},
            "sdk_pulp_vellum_archive_digests": dict(self.provenance),
        }
        for name, value in values.items():
            with self.subTest(name=name), self.assertRaises(ValueError):
                validate_required_observation({**value, "status": "failed"}, name, self.provenance)
        for sdk in ("pulp", "vellum"):
            digest = "a" * 64 if sdk == "pulp" else "b" * 64
            value = {**self.provenance, sdk: {"archive_sha256": digest, "status": "failed"}}
            with self.subTest(sdk=sdk), self.assertRaises(ValueError):
                validate_required_observation(value, "sdk_pulp_vellum_archive_digests", self.provenance)

    def test_sdk_supplied_aliases_are_all_validated(self):
        for sdk, flat in (("pulp", "pulp_sdk_archive_sha256"), ("vellum", "vellum_archive_sha256")):
            digest = self.provenance[flat]
            for override in ({flat: None, sdk: {"archive_sha256": digest}}, {sdk: None}, {sdk: {}}, {sdk: {"archive_sha256": None}}):
                with self.subTest(sdk=sdk, override=override), self.assertRaises(ValueError):
                    validate_required_observation({**self.provenance, **override}, "sdk_pulp_vellum_archive_digests", self.provenance)

    def test_status_counters_use_ascii_digits(self):
        for prefix in ("GPU blocks", "fallback", "CPU NAM"):
            for digit in ("١", "²"):
                with self.subTest(prefix=prefix, digit=digit), self.assertRaisesRegex(ValueError, "non-negative"):
                    validate_gpu_status_observation(f"GPU audio · {prefix} {digit}", "gpu_status_message")

    def test_a2_worker_counts_stay_visible_in_a_receipt(self):
        for workers in ("realtime 1 · SDK fallback 0", "realtime 0 · SDK fallback 1", "realtime 2 · SDK fallback 1"):
            value = f"GPU audio · GPU blocks 40 · Fallback 0 · A2 workers {workers} · +768 samples"
            self.assertEqual(validate_gpu_status_observation(value, "gpu_status_message"), value)
        for value in ("CPU audio · Fallback 0 · A2 workers realtime 1 · SDK fallback 0 · GPU preferred",
                      "CPU fallback · GPU blocks 0 · Fallback 40 · A2 workers realtime 1 · SDK fallback 0 · +768 samples",
                      "GPU audio · A2 workers realtime 1 · SDK fallback 0 · GPU blocks 40 · Fallback 0",
                      "GPU audio · GPU blocks 40 · Fallback 0 · A2 workers realtime -1 · SDK fallback 1 · +768 samples",
                      "GPU audio · GPU blocks 40 · Fallback 0 · A2 workers realtime ١ · SDK fallback 0 · +768 samples",
                      "GPU audio · GPU blocks 40 · Fallback 0 · SDK fallback 1 · +768 samples"):
            with self.subTest(value=value), self.assertRaisesRegex(ValueError, "malformed A2 worker|unsupported detail"):
                validate_gpu_status_observation(value, "gpu_status_message")

    def test_cpu_status_detail_whitespace(self):
        for value in ("CPU audio ·  GPU blocks 1", "CPU audio ·  fallback 1", "CPU audio · arbitrary"):
            with self.subTest(value=value), self.assertRaises(ValueError):
                validate_gpu_status_observation(value, "gpu_status_message")

    def test_strict_observations_accept_only_success_forms(self):
        for value in (True, {"passed": True}, {"status": "verified"}, "complete"):
            self.assertEqual(observation_value(value, "load_result", strict=True), value)
        for value in (0, 1, [], ["passed"], {"status": "failed"}, "failed"):
            with self.assertRaises(ValueError):
                observation_value(value, "load_result", strict=True)

    def test_success_never_overrides_explicit_failure_fields(self):
        for key in ("failed", "failure", "exception", "error", "Failed", "ERROR"):
            with self.subTest(key=key), self.assertRaises(ValueError):
                observation_value({"passed": True, key: True}, "load_result", strict=True)
            with self.subTest(key=key), self.assertRaises(ValueError):
                validate_path_observation({"path": "CPU", key: "failed"}, "GPU_or_CPU_path")
        for value in ({"passed": True, "error": None}, {"status": "passed", "failed": False}):
            self.assertEqual(observation_value(value, "load_result", strict=True), value)

    def test_path_aliases_must_agree(self):
        self.assertEqual(validate_path_observation("GPU", "GPU_or_CPU_path"), "GPU")
        self.assertEqual(validate_path_observation(
            {"path": "CPU", "selected_path": "CPU"}, "GPU_or_CPU_path")["path"], "CPU")
        with self.assertRaisesRegex(ValueError, "contradictory path aliases"):
            validate_path_observation({"path": "GPU", "selected_path": "CPU"}, "GPU_or_CPU_path")

    def test_a1_delivery_refusal_requires_cpu_status(self):
        for prefix in ("CPU audio", "CPU audio · GPU preferred"):
            detail = prefix + " · A1 uses CPU to prevent audio gaps on this Mac"
            self.assertEqual(validate_gpu_status_observation(detail, "gpu_status_message"), detail)
            with self.assertRaisesRegex(ValueError, "contradicts"):
                validate_gpu_status_observation({"path": "GPU", "message": detail}, "gpu_status_message")
            with self.assertRaisesRegex(ValueError, "unsupported detail"):
                validate_gpu_status_observation(detail + " · GPU blocks 1", "gpu_status_message")

    def test_gpu_status_requires_path_consistency_and_no_failure(self):
        self.assertEqual(validate_gpu_status_observation("GPU audio · GPU blocks 1", "gpu_status_message"),
                         "GPU audio · GPU blocks 1")
        self.assertEqual(validate_gpu_status_observation("GPU audio · +384 samples", "gpu_status_message"),
                         "GPU audio · +384 samples")
        self.assertEqual(validate_gpu_status_observation("GPU ready · +384 samples", "gpu_status_message"),
                         "GPU ready · +384 samples")
        self.assertEqual(validate_gpu_status_observation(
            {"path": "GPU", "message": "GPU audio"}, "gpu_status_message")["path"], "GPU")
        for value in (
                {"path": "CPU", "message": "GPU audio"},
                {"path": "GPU", "message": "GPU audio failed"},
                {"path": "GPU", "message": "GPU audio", "success": False},
                {"path": "GPU", "message": "GPU audio", "Status": "failed"},
                {"path": "GPU", "message": "GPU audio", "status": "GPU ready"},
        ):
            with self.assertRaises(ValueError):
                validate_gpu_status_observation(value, "gpu_status_message")

        for value in ("GPU audio could not start", "GPU audio is disabled by configuration",
                      "GPU audio · GPU audio could not start", "GPU audio · GPU blocks -1",
                      "GPU audio · GPU blocks nonsense", "GPU audio · GPU blocks 0",
                      "GPU + CPU fallback · GPU blocks 0 · Fallback 12 · +384 samples",
                      "GPU ready · GPU blocks 12", "GPU audio · GPU blocks 1 · GPU blocks 0",
                      "GPU audio · fallback 1 · fallback 2",
                      "GPU audio · CPU NAM 1 · CPU NAM 2",
                      "GPU audio · GPU blocks 1 · +384 samples · +1536 samples",
                      "CPU audio · GPU preferred · Audio processing has not started",
                      "CPU audio · GPU blocks 1 · GPU blocks 0",
                      "CPU audio · GPU preferred · GPU audio supports 44.1, 48 and 96 kHz hosts",
                      "Audio engine unknown · +384 samples", "CPU audio · GPU audio",
                      "CPU audio · Audio engine unknown"):
            with self.assertRaises(ValueError):
                validate_gpu_status_observation(value, "gpu_status_message")
        for value in ("CPU audio · GPU preferred · No compatible GPU adapter",
                      "CPU audio · GPU preferred · Only a software GPU adapter is available"):
            with self.assertRaises(ValueError):
                validate_gpu_status_observation(value, "gpu_status_message")

    def test_grouped_observation_covers_instances_and_aliases(self):
        valid = {"membership": [1, 2, 3, 4], "sequence": [1, 2, 3, 4]}
        self.assertEqual(validate_grouped_observation(valid, "grouped", 4), valid)
        for value, count in (
                ({"membership": [1], "sequence": [1]}, 4),
                ({"membership": [None], "sequence": [None]}, 1),
                ({"membership": [1, 2, 3, 4], "sequence": [1, 2, 3, 4],
                  "output_sequence": [1, 1, 1, 1]}, 4),
                ({"membership": [1], "sequence": [1], "status": "failed"}, 1),
        ):
            with self.assertRaises(ValueError):
                validate_grouped_observation(value, "grouped", count)

    def test_eligibility_requires_boolean_success_and_reason(self):
        valid = {"gpu_eligible": True, "reason": "GPU available"}
        self.assertEqual(validate_eligibility_observation(valid, "eligibility"), valid)
        for value in (
                {"gpu_eligible": None, "reason": "bad"},
                {"eligible": False, "reason": "unavailable"},
                {"gpu_eligible": False, "reason": "unavailable"},
                {"gpu_eligible": True, "reason": "ok", "status": "failed"},
                {"eligible": True, "reason": "GPU available", "eligibility_reason": "GPU unavailable"},
                {"eligible": True, "reason": "GPU available", "eligibility_reason": 1},
        ):
            with self.assertRaises(ValueError):
                validate_eligibility_observation(value, "eligibility")

    def test_unavailable_gpu_requires_an_explicit_successful_fallback(self):
        valid = {"eligible": True, "gpu_eligible": False, "reason": "Branched rig"}
        self.assertEqual(validate_eligibility_observation(valid, "eligibility"), valid)
        for change in ({"eligible": False}, {"eligible": 1}, {"gpu_eligible": 0},
                       {"status": "failed"}, {"reason": ""}):
            with self.subTest(change=change), self.assertRaises(ValueError):
                validate_eligibility_observation(dict(valid, **change), "eligibility")

    def test_deadline_aliases_and_fallback_must_pass(self):
        valid = {"deadline_met": True, "fallback": {"passed": True}}
        self.assertEqual(validate_deadline_observation(valid, "deadline"), valid)
        for value in (
                {"deadline_met": True, "within_deadline": False, "fallback": {"passed": True}},
                {"deadline_met": True, "fallback": {"passed": True},
                 "fallback_result": {"passed": False}},
                {"deadline_met": True, "fallback": {"passed": True}, "status": "failed"},
        ):
            with self.assertRaises(ValueError):
                validate_deadline_observation(value, "deadline")

        for value in (
                {"deadline_met": True, "within_deadline": 1, "fallback": True},
                {"deadline_met": True, "fallback": True, "fallback_result": 1},
        ):
            with self.assertRaises(ValueError):
                validate_deadline_observation(value, "deadline")

    def test_sdk_archive_digests_bind_to_provenance(self):
        valid = {"pulp_sdk_archive_sha256": "a" * 64, "vellum_archive_sha256": "b" * 64}
        self.assertEqual(validate_required_observation(
            valid, "sdk_pulp_vellum_archive_digests", self.provenance), valid)
        contradictory = {
            **valid, "pulp": {"archive_sha256": "c" * 64},
        }
        with self.assertRaisesRegex(ValueError, "contradictory Pulp"):
            validate_required_observation(contradictory, "sdk_pulp_vellum_archive_digests", self.provenance)

    def test_required_observation_dispatches_numeric_and_timestamp_schemas(self):
        self.assertEqual(validate_required_observation(44100, "sample_rate", self.provenance), 44100)
        self.assertEqual(validate_required_observation(0, "impulse_latency_frames", self.provenance), 0)
        timestamp = datetime.now(timezone.utc).replace(microsecond=0).isoformat().replace("+00:00", "Z")
        self.assertEqual(validate_required_observation(timestamp, "receipt_timestamp_utc", self.provenance), timestamp)
        with self.assertRaises(ValueError):
            validate_required_observation(-1, "impulse_latency_frames", self.provenance)
        for name, value in (("sample_rate", 192000), ("block_size", 16), ("instance_count", 2)):
            with self.assertRaises(ValueError):
                validate_required_observation(value, name, self.provenance)

    def test_identity_observations_require_fields(self):
        for name in ("host_version_and_build", "plugin_format_and_path", "loaded_module_identity"):
            with self.assertRaisesRegex(ValueError, "must include|must be"):
                validate_required_observation({}, name, self.provenance)
        malformed = {
            "module_path": True, "bundle_path": 0, "bundle_sha256": "invalid", "process_id": -1,
        }
        with self.assertRaises(ValueError):
            validate_required_observation(malformed, "loaded_module_identity", self.provenance)

    def test_every_group_alias_is_structurally_validated(self):
        malformed = {
            "membership": [1], "members": [True], "sequence": [1],
        }
        with self.assertRaises(ValueError):
            validate_grouped_observation(malformed, "grouped", 1)
        contradictory = {
            "membership": [{"instance_id": 1, "id": 2}], "sequence": [1],
        }
        with self.assertRaises(ValueError):
            validate_grouped_observation(contradictory, "grouped", 1)
        failed_member = {
            "membership": [{"id": 1, "passed": False}], "sequence": [1],
        }
        with self.assertRaises(ValueError):
            validate_grouped_observation(failed_member, "grouped", 1)

    def test_process_identity_requires_one_positive_pid(self):
        with self.assertRaises(ValueError):
            validate_required_observation("pid=0", "plugin_process_identity", self.provenance)
        with self.assertRaises(ValueError):
            validate_required_observation("pid=123 pid=456", "plugin_process_identity", self.provenance)
        for value in ("pid=123.5", "pid=123-456"):
            with self.assertRaises(ValueError):
                validate_required_observation(value, "plugin_process_identity", self.provenance)

    def test_a1_pdc_rounds_the_serial_sum_once(self):
        self.assertEqual(A1_PDC[44100], {1: 382, 3: 1087})
        self.assertEqual(A1_PDC[48000], {1: 384, 3: 1152})
        self.assertEqual(A1_PDC[96000], {1: 844, 3: 2380})

    def a1_binding(self, rate=48000, stages=1, **changes):
        added = {44100: 353, 48000: 384, 96000: 768}[rate] if stages == 1 else \
            {44100: 1058, 48000: 1152, 96000: 2304}[rate]
        value = {
            "model_sha256": A1_MODEL_SHA256, "model_sample_rate": 48000,
            "profile": "A1 WaveNet", "stage_count": stages, "lead_blocks": 2,
            "stage_delay_samples": 384, "reported_pdc_samples": A1_PDC[rate][stages],
            "gpu_added_latency_samples": added,
        }
        value.update(changes)
        return value

    def test_a1_binding_keeps_impulse_measurement_separate_from_pdc(self):
        binding = self.a1_binding()
        self.assertEqual(
            validate_a1_gpu_binding(binding, 48000, "GPU audio · +384 samples", 512)["reported_pdc_samples"],
            384)
        with self.assertRaisesRegex(ValueError, "reported PDC"):
            validate_a1_gpu_binding(self.a1_binding(reported_pdc_samples=512), 48000,
                                    "GPU audio · +512 samples", 512)
        with self.assertRaisesRegex(ValueError, "added latency"):
            validate_a1_gpu_binding(self.a1_binding(gpu_added_latency_samples=512), 48000,
                                    "GPU audio · +512 samples", 512)

    def test_a1_binding_rejects_foreign_identity_and_contradictions(self):
        for change in (
                {"model_sha256": "0" * 64}, {"model_sample_rate": 44100},
                {"profile": "A2"}, {"stage_count": 4}, {"lead_blocks": 3},
                {"stage_delay_samples": 512}, {"reported_pdc_samples": 1087},
        ):
            with self.subTest(change=change), self.assertRaises(ValueError):
                validate_a1_gpu_binding(self.a1_binding(**change), 48000,
                                        "GPU audio · +384 samples", 512)
        with self.assertRaisesRegex(ValueError, "contradictory"):
            validate_a1_gpu_binding(self.a1_binding(model_sha="0" * 64), 48000,
                                    "GPU audio · +384 samples", 512)
        missing = self.a1_binding()
        missing.pop("profile")
        with self.assertRaisesRegex(ValueError, "missing"):
            validate_a1_gpu_binding(missing, 48000, "GPU audio · +384 samples", 512)

    def test_a1_binding_accepts_one_and_three_serial_stages_at_all_rates(self):
        for rate in (44100, 48000, 96000):
            for stages in (1, 3):
                added = A1_PDC[rate][stages] - {44100: 29, 48000: 0, 96000: 76}[rate]
                with self.subTest(rate=rate, stages=stages):
                    self.assertEqual(validate_a1_gpu_binding(
                        self.a1_binding(rate, stages), rate,
                        f"GPU audio · +{added} samples", 512)["stage_count"], stages)


if __name__ == "__main__":
    unittest.main()
