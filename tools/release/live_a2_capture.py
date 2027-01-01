"""Check an independently pinned A2 observation against a verified cell."""
from __future__ import annotations

from live_receipt_schema import (
    REQUIRED_RECEIPT_FIELDS, SIGNIN_FIELDS, STRICT_OBSERVATIONS, grouped_identities, object_value,
    require, text_value,
)


CELL_FIELDS = {
    "package_sha256", "plugin_bundle_sha256", "loaded_module_sha256", "host", "format",
    "sample_rate", "block_size", "instance_count", "a2_session_id", "fixture_sha256",
    "model_sha256", "a2_model_variant", "a2_model_id", "a2_calibration_record",
    "a2_calibration_record_sha256", "reported_pdc_samples", "rendered_output_sha256",
}
RECEIPT_FIELDS = CELL_FIELDS | REQUIRED_RECEIPT_FIELDS.difference(SIGNIN_FIELDS) | {
    "signin_record_sha256", "a2_raw_lane_sha256", "a2_replay_sha256",
    "schema", "status", "claims", "prepared_only", "diagnostic_only", "blocking_readback",
    "diagnostic_probe", "private_probe", "provenance", "render_source", "a2_execution_mode",
    "a2_realtime_basis", "a2_nam", "a2_instance_bindings", "a2_lane_evidence",
}
ZERO_COUNTERS = {"scheduled_deadline_misses", "callback_overruns", "protected_blocks"}


def _passed(value):
    return value is True or (isinstance(value, dict) and set(value) == {"passed"} and value["passed"] is True)


def _check_strict_observations(receipt):
    for name in STRICT_OBSERVATIONS.difference(SIGNIN_FIELDS):
        require(_passed(receipt[name]), f"expected exact successful A2 {name}")


def check_receipt_fields(receipt):
    """Keep redundant selections and unvalidated telemetry out of the receipt."""
    require(set(receipt) <= RECEIPT_FIELDS, "unexpected A2 receipt fields")
    _check_strict_observations(receipt)
    text_value(receipt.get("a2_session_id"), "A2 session ID")
    require(set(receipt["loaded_module_identity"]) == {"process_id", "module_path", "bundle_path", "bundle_sha256"}
            and set(receipt["plugin_format_and_path"]) == {"format", "path"}, "ambiguous A2 product identity")
    group = object_value(receipt["grouped_instance_membership_and_sequence"], "A2 group")
    require(set(group) == {"membership", "sequence"}, "expected matching A2 membership and sequence")
    identities = [binding["group_identity"] for binding in receipt["a2_instance_bindings"]]
    for members in group.values():
        require(
            isinstance(members, list) and all(type(member) in (str, int) for member in members),
            "expected ordered A2 group IDs only",
        )
    groups = grouped_identities(group, "grouped_instance_membership_and_sequence",
                                receipt["instance_count"])
    require(groups == identities, "expected ordered A2 group IDs only")
    summary = object_value(receipt["grouped_deadline_and_fallback"], "A2 deadline summary")
    require(set(summary) == {"deadline_met", "fallback"} and summary["deadline_met"] is True
            and _passed(summary["fallback"]), "expected exact A2 deadline and fallback summary")
    require(set(receipt["fallback_eligibility_and_reason"]) == {"eligible", "gpu_eligible", "reason"},
            "unexpected A2 fallback fields")
    for key, names in (("gpu_status_message", ("message", "status")), ("GPU_or_CPU_path", ("path",))):
        value = receipt[key]
        require(isinstance(value, str) or (isinstance(value, dict) and len(value) == 1
                                          and next(iter(value)) in names), f"ambiguous A2 {key}")


def _match(row, expected, extra, label):
    require(set(row) == set(expected) | extra, f"expected exact {label} fields")
    for key, value in expected.items():
        require(type(row[key]) is type(value) and row[key] == value, f"{label} mismatch for {key}")


def _check_trace(callbacks, count, block, rate, epoch, lane):
    label = f"A2 lane {lane} callback"
    require(isinstance(callbacks, list) and len(callbacks) == count, f"incomplete {label} trace")
    period_numerator = block * 1_000_000_000
    for index, callback in enumerate(callbacks):
        row = object_value(callback, label)
        # Round the cumulative frame offset once, never the individual periods.
        scheduled = epoch + index * period_numerator // rate
        _match(row, {"index": index, "frames": block, "scheduled_start_ns": scheduled},
               {"actual_start_ns", "start_delay_ns", "execution_ns"}, f"{label} {index}")
        start = row["actual_start_ns"]
        delay, execution = row["start_delay_ns"], row["execution_ns"]
        require(type(delay) is int and delay >= 0 and type(start) is int and start == scheduled + delay
                and type(execution) is int and execution > 0 and (delay + execution) * rate <= period_numerator,
                f"{label} {index} has invalid timing or exceeded its deadline")


def verify(capture, receipt, *, require_processor_ids):
    expected = {key: receipt[key] for key in CELL_FIELDS}
    loaded = receipt["loaded_module_identity"]
    expected.update(schema="tone3000.live-a2-capture.v1", process_id=loaded["process_id"],
                    module_path=loaded["module_path"])
    _match(capture, expected, {"callback_count", "frames", "monotonic_epoch_ns", "lanes"}, "A2 capture")
    epoch = capture["monotonic_epoch_ns"]
    require(type(epoch) is int and epoch >= 0, "invalid A2 monotonic epoch")
    rate, block = receipt["sample_rate"], receipt["block_size"]
    count, frames = capture["callback_count"], capture["frames"]
    require(type(count) is int and count > 0 and type(frames) is int and frames == count * block,
            "incorrect A2 measurement window")
    # Whole quanta make the expected steady-state delta independent of resampler phase.
    quanta, remainder = divmod(frames * 48000, rate * 128)
    require(remainder == 0 and quanta >= 2, "A2 window requires multiple whole model quanta")
    lanes = capture["lanes"]
    require(isinstance(lanes, list) and len(lanes) == receipt["instance_count"], "missing A2 capture lanes")
    if require_processor_ids:
        # The four-processor Standalone release cells fix the heard lane at 0 (--a2-heard-lane 0), so the
        # device output the receipt renders is lane 0's own output, and no other lane's.
        require(receipt["rendered_output_sha256"] == receipt["a2_lane_evidence"][0]["output_sha256"],
                "the rendered output must be the heard lane 0's output")
    for index, row in enumerate(lanes):
        lane = object_value(row, "A2 capture lane")
        binding = receipt["a2_instance_bindings"][index]
        observed = receipt["a2_lane_evidence"][index]
        expected = {key: binding[key] for key in ("index", "group_identity", "selected_child_index", "model_id")}
        if require_processor_ids:
            expected.update(process_id=loaded["process_id"], processor_id=binding["processor_id"])
        expected.update({key: observed[key] for key in ("excitation_sha256", "output_sha256", "gpu_status",
                                                       "added_latency_samples", "deadline_met", "fallback_blocks")})
        expected["final_gpu_blocks"] = observed["gpu_blocks"]
        expected.update(dict.fromkeys(ZERO_COUNTERS, 0))
        _match(lane, expected, {"initial_gpu_blocks", "callbacks"}, f"A2 capture lane {index}")
        initial = lane["initial_gpu_blocks"]
        require(type(initial) is int and initial >= 0 and lane["final_gpu_blocks"] - initial == quanta,
                f"A2 lane {index} GPU delivery differs from the measured window")
        _check_trace(lane["callbacks"], count, block, rate, epoch, index)
