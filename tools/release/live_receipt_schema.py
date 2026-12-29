"""Standalone schemas for TONE3000 live-host receipt observations.

This module contains only JSON observation validation and provenance helpers.
It does not read files, inspect bundles, launch hosts, or make live-host claims.
The executable verifier composes these schemas with measured identity checks.
"""
from __future__ import annotations

from datetime import datetime, timedelta
import re


HEX64 = re.compile(r"[0-9a-f]{64}\Z")
COMMIT = re.compile(r"[0-9a-f]{40}|[0-9a-f]{64}\Z")
TIMESTAMP = re.compile(r"[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}(?:\.[0-9]{1,6})?Z\Z")
REQUIRED_PROVENANCE = (
    "source_commit",
    "pulp_version",
    "pulp_source_commit",
    "pulp_sdk_archive_sha256",
    "vellum_version",
    "vellum_archive_sha256",
)
RATES = {44100, 48000, 96000}
BLOCK_SIZES = {32, 64, 128}
INSTANCE_COUNTS = {1, 4}
# The A1 transport is a 48 kHz model-rate stage.  Its two lead blocks and
# one adapter block make 384 model samples per serial stage.  Host conversion
# latency is separate from the stage delay and is added after the serial sum.
A1_MODEL_SHA256 = "ceb53469a19ce278e2235da982ae676cb8d5451a8de22a7ecc7a2617d07224d1"
A1_MODEL_RATE = 48000
A1_LEAD_BLOCKS = 2
A1_STAGE_DELAY_SAMPLES = 384
A1_CONVERSION_LATENCY = {44100: 29, 48000: 0, 96000: 76}
A1_STAGE_COUNTS = {1, 3}
A1_PDC = {
    rate: {
        stages: conversion + ((stages * A1_STAGE_DELAY_SAMPLES * rate + 24000) // 48000)
        for stages in A1_STAGE_COUNTS
    }
    for rate, conversion in A1_CONVERSION_LATENCY.items()
}
PINNED_FIXTURE_SHA256 = "dc83b0f90c0ee5032cd4147c20532296ec4e2d7a742dcf1ff57ce32134a52f80"
MAX_RECEIPT_AGE = timedelta(days=30)
MAX_FUTURE_SKEW = timedelta(minutes=5)

STRICT_OBSERVATIONS = {
    "load_result", "audio_render_result", "catalog_auth_persisted", "explicit_logout",
    "cpu_fallback_result", "full_tail_completed", "state_restore_after_restart",
    "no_dialog_or_error", "editor_open_and_close", "editor_rendering_separate_from_audio",
    "fresh_host_restart", "model_changes",
}

# Observed once per format, at one sign-in, and kept in that format's record.
# A cell names the record by SHA-256 and never carries these itself.
SIGNIN_FIELDS = ("catalog_auth_persisted", "explicit_logout")
SIGNIN_SCHEMA = "tone3000.live-signin-record.v1"
SIGNIN_RECORD_FIELDS = {
    "schema", "status", "host", "format", "plugin_bundle_sha256", "source_commit",
    "manifest_sha256", "recorded_timestamp_utc", *SIGNIN_FIELDS,
}
REQUIRED_RECEIPT_FIELDS = {
    "host_version_and_build", "plugin_format_and_path", "plugin_process_identity",
    "plugin_bundle_sha256", "loaded_module_identity", "loaded_module_sha256",
    "fixture_sha256", "load_result", "audio_render_result", "receipt_timestamp_utc",
    "sample_rate", "block_size", "instance_count",
    "grouped_instance_membership_and_sequence", "catalog_auth_persisted", "explicit_logout",
    "GPU_or_CPU_path", "rendered_output_sha256", "gpu_status_message",
    "cpu_fallback_result", "fallback_eligibility_and_reason", "grouped_deadline_and_fallback",
    "impulse_latency_frames", "full_tail_completed", "state_restore_after_restart",
    "no_dialog_or_error", "editor_open_and_close", "editor_rendering_separate_from_audio",
    "fresh_host_restart", "model_changes", "sdk_pulp_vellum_archive_digests",
}


# The keys that state a result. Every one supplied to an observation is checked.
RESULT_FIELDS = ("passed", "success", "verified", "ok", "result", "state", "status",
                 "error", "failure", "failed", "exception")


def require(condition: bool, message: str) -> None:
    if not condition:
        raise ValueError(message)


def object_value(value, name: str) -> dict:
    require(isinstance(value, dict), f"{name} must be an object")
    return value


def text_value(value, name: str) -> str:
    require(isinstance(value, str) and value.strip(), f"{name} must be non-empty text")
    return value


def present(value) -> bool:
    return value is not None and value is not False and value != "" and value != [] and value != {}


def digest_value(value, name: str) -> str:
    value = text_value(value, name)
    require(HEX64.fullmatch(value) is not None, f"{name} must be a lowercase SHA-256")
    return value


def commit_value(value, name: str) -> str:
    value = text_value(value, name)
    require(COMMIT.fullmatch(value) is not None,
            f"{name} must be lowercase hexadecimal source identity")
    return value


def timestamp_value(value) -> datetime:
    text = text_value(value, "receipt_timestamp_utc")
    require(TIMESTAMP.fullmatch(text) is not None,
            "receipt_timestamp_utc must use strict UTC ISO-8601 notation")
    try:
        parsed = datetime.fromisoformat(text[:-1] + "+00:00")
    except ValueError as error:
        raise ValueError("receipt_timestamp_utc is not ISO-8601") from error
    require(parsed.utcoffset().total_seconds() == 0, "receipt_timestamp_utc must be UTC")
    return parsed


def observation_value(value, name: str, *, strict: bool = False):
    if strict:
        require(isinstance(value, (bool, dict, str)),
                f"required observation {name} has an unsupported result type")
    require(present(value), f"receipt is missing required field {name}")
    failure_words = {"false", "fail", "failed", "error", "errored", "invalid",
                     "no", "rejected", "timeout", "timed_out", "aborted", "pending"}
    if isinstance(value, bool):
        require(value, f"required observation {name} failed")
    if isinstance(value, dict):
        recognized = _explicit_result_fields(value, name)
        if strict:
            require(recognized, f"required observation {name} has no success result")
    if isinstance(value, str):
        if strict:
            require(value.strip().casefold() in {"ok", "pass", "passed", "success", "succeeded",
                                                  "verified", "complete", "completed"},
                    f"required observation {name} failed")
        else:
            require(value.strip().casefold() not in failure_words,
                    f"required observation {name} failed")
    return value


def _explicit_result_fields(value, name: str, *, status_is_message: bool = False) -> bool:
    """Check every supplied result, even when another field already reports success."""
    recognized = False
    success_words = {"ok", "pass", "passed", "success", "succeeded",
                     "verified", "complete", "completed"}
    for key, result in value.items():
        require(isinstance(key, str), f"required observation {name} needs text keys")
        field = key.casefold()
        if field == "status" and status_is_message:
            require(key == field, f"required observation {name} has ambiguous status")
            continue
        if field in {"passed", "success", "verified", "ok"}:
            require(field == key and result is True, f"required observation {name} failed")
            recognized = True
        elif field in {"result", "state", "status"}:
            require(field == key and isinstance(result, str) and result.strip().casefold() in success_words,
                    f"required observation {name} failed")
            recognized = True
        elif field in {"error", "failure", "failed", "exception"}:
            require(result is False or result is None or result == "",
                    f"required observation {name} failed")
    return recognized


def validate_path_observation(value, name: str):
    allowed = {"gpu", "cpu"}
    if isinstance(value, str):
        require(value.strip().casefold() in allowed,
                f"required observation {name} must identify GPU or CPU")
        return value
    require(isinstance(value, dict), f"required observation {name} must identify GPU or CPU")
    _explicit_result_fields(value, name)
    aliases = [value[key] for key in ("path", "selected_path") if key in value]
    require(aliases and all(isinstance(path, str) and path.strip().casefold() in allowed
                            for path in aliases),
            f"required observation {name} must identify GPU or CPU")
    require(len({path.strip().casefold() for path in aliases}) == 1,
            f"required observation {name} has contradictory path aliases")
    return value


def path_name(value) -> str:
    validate_path_observation(value, "GPU_or_CPU_path")
    if isinstance(value, str):
        return value.strip().casefold()
    return value.get("path", value.get("selected_path")).strip().casefold()


# GpuStatusText.hpp names the A2 workers right after the block counts, and only
# when a stage has one. Match its exact text, not the case-folded status.
A2_WORKERS = re.compile(r" · Fallback [0-9]+( · A2 workers realtime (0|[1-9][0-9]*) · SDK fallback (0|[1-9][0-9]*))(?= · )")


def a2_worker_counts(status: str):
    """The (realtime, SDK fallback) stages in a full status, or None if it names no worker."""
    if not re.search("a2 workers|sdk fallback", status, re.IGNORECASE):
        return None
    found = A2_WORKERS.search(status)
    require(found is not None and status.casefold().count("a2 workers") == status.casefold().count("sdk fallback") == 1
            and (found[2], found[3]) != ("0", "0"), "GPU status has malformed A2 worker counts")
    return int(found[2]), int(found[3])


def validate_gpu_status_observation(value, name: str):
    labels = {"cpu audio", "cpu fallback", "gpu audio", "gpu ready",
              "gpu + cpu fallback", "audio engine unknown"}
    failure_phrases = ("failed", "error", "invalid", "could not start",
                       "disabled by configuration", "unavailable",
                       "could not initialize", "transport preparation failed",
                       "no compatible gpu adapter", "only a software gpu adapter",
                       "gpu backend is unavailable", "gpu audio provider could not initialize",
                       "gpu audio does not support", "gpu audio supports 44.1, 48 and 96 khz hosts",
                       "audio processing has not started")

    def validate_status_text(status: str) -> str:
        if a2_worker_counts(status) is not None:
            # Neither CPU label is evidence for an A2 stage on the GPU.
            require(not status.strip().casefold().startswith(("cpu audio", "cpu fallback")),
                    f"required observation {name} CPU status has unsupported detail")
            status = status.replace(A2_WORKERS.search(status)[1], "")
        normalized = status.strip().casefold()
        label, separator, detail = normalized.partition(" · ")
        require(label in labels,
                f"required observation {name} must use a supported GPU status")
        require(label != "audio engine unknown",
                f"required observation {name} cannot use an indeterminate audio engine")
        require(not any(phrase in normalized for phrase in failure_phrases),
                f"required observation {name} must use a supported GPU status")
        block_counts = []
        fallback_counts = []
        cpu_stage_counts = []
        latency_values = []
        if separator and label in {"gpu audio", "gpu ready", "gpu + cpu fallback", "cpu fallback",
                                   "audio engine unknown"}:
            segments = [segment.strip() for segment in detail.split("·")]
            for segment in segments:
                if segment.startswith("gpu blocks "):
                    counter = segment.removeprefix("gpu blocks ")
                    require(re.fullmatch(r"[0-9]+", counter) is not None,
                            f"required observation {name} must use non-negative GPU block counts")
                    block_counts.append(int(counter))
                elif segment.startswith("fallback "):
                    counter = segment.removeprefix("fallback ")
                    require(re.fullmatch(r"[0-9]+", counter) is not None,
                            f"required observation {name} must use non-negative fallback counts")
                    fallback_counts.append(int(counter))
                elif segment.startswith("cpu nam "):
                    count = segment.removeprefix("cpu nam ")
                    require(re.fullmatch(r"[0-9]+", count) is not None,
                            f"required observation {name} must use non-negative CPU stage counts")
                    cpu_stage_counts.append(int(count))
                elif re.fullmatch(r"\+[0-9]+ samples", segment):
                    latency_values.append(int(segment.split()[0][1:]))
                else:
                    raise ValueError(f"required observation {name} has unsupported status detail")
            require(len(latency_values) <= 1 or all(item == latency_values[0] for item in latency_values),
                    f"required observation {name} has contradictory latency values")
            require(len(block_counts) == 1 or all(item == block_counts[0] for item in block_counts),
                    f"required observation {name} has contradictory GPU block counts")
            require(len(fallback_counts) == 1 or all(item == fallback_counts[0] for item in fallback_counts),
                    f"required observation {name} has contradictory fallback counts")
            require(len(cpu_stage_counts) == 1 or all(item == cpu_stage_counts[0] for item in cpu_stage_counts),
                    f"required observation {name} has contradictory CPU stage counts")
            if label == "gpu ready" and block_counts:
                require(block_counts[0] == 0,
                        f"required observation {name} GPU ready status must report zero GPU blocks")
            elif label in {"gpu audio", "gpu + cpu fallback"}:
                require(not block_counts or block_counts[0] > 0,
                        f"required observation {name} GPU audio status must report delivered GPU blocks")
        elif separator and label == "cpu audio":
            segments = [segment.strip() for segment in detail.split("·")]
            allowed_cpu_details = {
                "gpu preferred", "load an a1 wavenet model for gpu audio",
                "enable a bypassed a1 wavenet model", "branched rigs use cpu audio",
                "a2 and other slimmable models use cpu audio", "this nam architecture uses cpu audio",
                "gpu audio supports compatible a1 wavenet models", "gpu models must use 48 khz",
                "a1 uses cpu to prevent audio gaps on this mac",
                "no a2 gpu calibration was found for this mac. using cpu.",
            }
            require(all(segment in allowed_cpu_details for segment in segments),
                    f"required observation {name} CPU audio status has unsupported detail")
        return label

    if isinstance(value, str):
        validate_status_text(value)
        return value
    require(isinstance(value, dict), f"required observation {name} must identify a GPU or CPU status")
    _explicit_result_fields(value, name, status_is_message=True)
    path_aliases = [value[key] for key in ("path", "selected_path") if key in value]
    message_aliases = [value[key] for key in ("message", "status") if key in value]
    require(path_aliases and all(isinstance(path, str) and path.strip().casefold() in {"gpu", "cpu"}
                                for path in path_aliases),
            f"required observation {name} must identify a GPU or CPU status")
    require(len({path.strip().casefold() for path in path_aliases}) == 1,
            f"required observation {name} has contradictory path aliases")
    require(message_aliases and all(isinstance(message, str) and message.strip()
                                    for message in message_aliases),
            f"required observation {name} must include a status message")
    require(len({message.strip().casefold() for message in message_aliases}) == 1,
            f"required observation {name} has contradictory status aliases")
    status = validate_status_text(message_aliases[0])
    selected_path = path_aliases[0].strip().casefold()
    if status in {"gpu audio", "gpu ready", "gpu + cpu fallback"}:
        require(selected_path == "gpu",
                f"required observation {name} path contradicts its status message")
    elif status in {"cpu audio", "cpu fallback"}:
        require(selected_path == "cpu",
                f"required observation {name} path contradicts its status message")
    return value


def validate_a1_gpu_binding(value, sample_rate: int, status, impulse_latency_frames=None):
    """Match the release fixture and the host's compensation, independently of the impulse peak."""
    require(isinstance(value, dict), "A1 GPU delivery binding must be an object")
    require(type(sample_rate) is int and sample_rate in A1_PDC, "unsupported A1 host rate")
    fields = {"model_sha256", "model_sample_rate", "profile", "stage_count", "lead_blocks",
              "stage_delay_samples", "reported_pdc_samples", "gpu_added_latency_samples"}
    require(set(value) == fields, "missing or contradictory A1 binding fields")
    require(value["model_sha256"] == A1_MODEL_SHA256 and value["profile"] == "A1 WaveNet",
            "unexpected A1 model or profile")
    for key in fields - {"model_sha256", "profile"}:
        require(type(value[key]) is int, f"A1 {key} must be an integer")
    stages = value["stage_count"]
    require(stages in A1_STAGE_COUNTS and value["model_sample_rate"] == A1_MODEL_RATE and
            value["lead_blocks"] == A1_LEAD_BLOCKS and value["stage_delay_samples"] == A1_STAGE_DELAY_SAMPLES,
            "unexpected A1 stage count, model rate or lead")
    total = A1_PDC[sample_rate][stages]
    added = total - A1_CONVERSION_LATENCY[sample_rate]
    require(value["reported_pdc_samples"] == total, "A1 reported PDC does not match the serial rig")
    if isinstance(status, dict):
        status = status.get("message", status.get("status"))
    require(isinstance(status, str) and status.endswith(f" · +{added} samples") and
            value["gpu_added_latency_samples"] == added, "A1 added latency does not match the host")
    if impulse_latency_frames is not None:
        require(type(impulse_latency_frames) is int and impulse_latency_frames >= 0,
                "impulse latency must remain a non-negative measured frame count")
    return value


def _group_identity(value, name: str, index: int) -> str:
    if type(value) is int:
        require(value > 0, f"required observation {name} entry {index} must identify an instance")
        return str(value)
    if isinstance(value, str):
        identity = value.strip()
        require(identity, f"required observation {name} entry {index} must identify an instance")
        if re.fullmatch(r"[0-9]+", identity):
            require(int(identity) > 0, f"required observation {name} entry {index} must identify an instance")
            return str(int(identity))
        return identity
    if isinstance(value, dict):
        _explicit_result_fields(value, name)
        aliases = [key for key in ("instance_id", "instance", "id", "index", "name") if key in value]
        require(aliases, f"required observation {name} entry {index} must identify an instance")
        identities = [_group_identity(value[key], name, index) for key in aliases]
        require(all(identity == identities[0] for identity in identities[1:]),
                f"required observation {name} entry {index} has contradictory identity aliases")
        return identities[0]
    raise ValueError(f"required observation {name} entry {index} must identify an instance")


def grouped_identities(value, name: str, instance_count: int | None = None):
    """Return normalized instance IDs in the validated playback order."""
    require(isinstance(value, dict), f"required observation {name} must include membership and sequence")
    _explicit_result_fields(value, name)
    require(type(instance_count) is int and instance_count > 0,
            f"required observation {name} requires a positive instance count")
    def alias_ids(alias, alias_name):
        require(isinstance(alias, (list, tuple)) and len(alias) == instance_count,
                f"required observation {name} {alias_name} must cover all reported instances")
        ids = [_group_identity(item, name, index) for index, item in enumerate(alias)]
        require(len(set(ids)) == instance_count,
                f"required observation {name} {alias_name} must identify each instance exactly once")
        numeric = [re.fullmatch(r"[0-9]+", identity) is not None for identity in ids]
        require(all(numeric) or not any(numeric),
                f"required observation {name} {alias_name} mixes identity schemes")
        if all(numeric):
            require(set(ids) == {str(index) for index in range(1, instance_count + 1)},
                    f"required observation {name} {alias_name} does not cover instance IDs 1..{instance_count}")
        return ids

    membership_aliases = [(key, value[key]) for key in ("membership", "members", "groups", "instance_membership")
                          if key in value]
    sequence_aliases = [(key, value[key]) for key in ("sequence", "output_sequence", "order")
                        if key in value]
    require(membership_aliases, f"required observation {name} must include non-empty membership")
    require(sequence_aliases, f"required observation {name} must include non-empty sequence")
    membership_ids = alias_ids(membership_aliases[0][1], membership_aliases[0][0])
    for alias_name, alias in membership_aliases[1:]:
        require(alias_ids(alias, alias_name) == membership_ids,
                f"required observation {name} has contradictory membership aliases")
    sequence_ids = alias_ids(sequence_aliases[0][1], sequence_aliases[0][0])
    for alias_name, alias in sequence_aliases[1:]:
        require(alias_ids(alias, alias_name) == sequence_ids,
                f"required observation {name} has contradictory sequence aliases")
    require(sequence_ids == membership_ids,
            f"required observation {name} sequence does not cover grouped membership")
    return membership_ids


def validate_grouped_observation(value, name: str, instance_count: int | None = None):
    grouped_identities(value, name, instance_count)
    return value


def validate_eligibility_observation(value, name: str):
    require(isinstance(value, dict), f"required observation {name} must include eligibility and reason")
    _explicit_result_fields(value, name)
    has_eligible = "eligible" in value
    has_gpu_eligible = "gpu_eligible" in value
    eligible = value.get("eligible")
    gpu_eligible = value.get("gpu_eligible")
    reason_aliases = [value[key] for key in ("reason", "eligibility_reason") if key in value]
    require(reason_aliases,
            f"required observation {name} must include a reason")
    reasons = []
    for key in ("reason", "eligibility_reason"):
        if key in value:
            reasons.append(text_value(value[key], f"required observation {name}.{key}"))
    require(len({reason.strip().casefold() for reason in reasons}) == 1,
            f"required observation {name} has contradictory reason aliases")
    if has_eligible:
        require(type(eligible) is bool,
                f"required observation {name} must include a boolean eligibility")
        require(eligible,
                f"required observation {name} reports an ineligible fallback")
    if has_gpu_eligible:
        require(type(gpu_eligible) is bool,
                f"required observation {name} must include a boolean GPU eligibility")
        # A successful CPU fallback can coexist with an ineligible GPU.
        # An unavailable GPU alone does not prove that the fallback succeeded.
        require(gpu_eligible or eligible is True,
                f"required observation {name} needs explicit CPU fallback eligibility")
    require(has_eligible or has_gpu_eligible,
            f"required observation {name} must include a boolean eligibility")
    return value


def validate_deadline_observation(value, name: str):
    require(isinstance(value, dict), f"required observation {name} must include deadline and fallback")
    _explicit_result_fields(value, name)
    deadline_aliases = [value[key] for key in ("deadline_met", "within_deadline") if key in value]
    require(deadline_aliases, f"required observation {name} must include deadline and fallback")
    require(all(type(item) is bool for item in deadline_aliases),
            f"required observation {name} deadline aliases must be boolean")
    require(len(deadline_aliases) == 1 or all(item == deadline_aliases[0] for item in deadline_aliases[1:]),
            f"required observation {name} has contradictory deadline aliases")
    fallback_aliases = [value[key] for key in ("fallback", "fallback_result") if key in value]
    require(fallback_aliases, f"required observation {name} must include deadline and fallback")
    for index, fallback_alias in enumerate(fallback_aliases):
        observation_value(fallback_alias, f"{name}.fallback[{index}]", strict=True)
    require(len(fallback_aliases) == 1 or all(item == fallback_aliases[0] for item in fallback_aliases[1:]),
            f"required observation {name} has contradictory fallback aliases")
    deadline = deadline_aliases[0]
    fallback = fallback_aliases[0]
    require(type(deadline) is bool and deadline,
            f"required observation {name} reports a missed deadline")
    observation_value(fallback, f"{name}.fallback", strict=True)
    return value


def validate_sdk_archive_observation(value, name: str, manifest_provenance: dict):
    require(isinstance(value, dict), f"required observation {name} must be an object")
    _explicit_result_fields(value, name)
    for sdk, flat in (("pulp", "pulp_sdk_archive_sha256"), ("vellum", "vellum_archive_sha256")):
        digests = []
        if flat in value:
            digests.append(digest_value(value[flat], f"{name}.{flat}"))
        if sdk in value:
            nested = object_value(value[sdk], f"{name}.{sdk}")
            _explicit_result_fields(nested, f"{name}.{sdk}")
            digests.append(digest_value(nested.get("archive_sha256"), f"{name}.{sdk}.archive_sha256"))
        require(digests, f"required observation {name} must include {sdk} archive digest")
        require(all(item == digests[0] for item in digests),
                f"required observation {name} has contradictory {sdk.capitalize()} digests")
        require(digests[0] == manifest_provenance[flat],
                f"required observation {name} {sdk.capitalize()} archive digest does not match manifest")
    return value


def validate_required_observation(value, name: str, manifest_provenance: dict,
                                  instance_count: int | None = None):
    require(name in REQUIRED_RECEIPT_FIELDS, f"unsupported required receipt field {name}")
    if name in STRICT_OBSERVATIONS:
        return observation_value(value, name, strict=True)
    if name in {"host_version_and_build", "plugin_format_and_path", "loaded_module_identity"}:
        require(isinstance(value, dict), f"required observation {name} must be an object")
        _explicit_result_fields(value, name)
        if name == "host_version_and_build":
            for key in ("path", "bundle_id", "version", "build"):
                text_value(value.get(key), f"required observation {name}.{key}")
        elif name == "plugin_format_and_path":
            text_value(value.get("format"), f"required observation {name}.format")
            text_value(value.get("path"), f"required observation {name}.path")
        else:
            text_value(value.get("module_path"), f"required observation {name}.module_path")
            text_value(value.get("bundle_path"), f"required observation {name}.bundle_path")
            digest_value(value.get("bundle_sha256"), f"required observation {name}.bundle_sha256")
            require(type(value.get("process_id")) is int and value["process_id"] > 0,
                    f"required observation {name}.process_id must be positive")
        return value
    if name == "plugin_process_identity":
        require(isinstance(value, str), f"required observation {name} must identify a process id")
        fields = value.split()
        require(fields and all(re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*=[^\s=]+", field)
                               for field in fields),
                f"required observation {name} must use process fields")
        # Process identity is a positive identity observation. Reject result
        # fields that could smuggle a failed or unverified observation through
        # an otherwise valid-looking ``pid=...`` string.
        success_words = {"ok", "pass", "passed", "success", "succeeded",
                         "verified", "complete", "completed", "true", "yes", "1"}
        result_fields = {"passed", "success", "verified", "ok", "status", "result", "state"}
        failure_fields = {"error", "failure", "failed", "exception"}
        failure_fragments = ("error", "fail", "exception", "timeout")
        for field in fields:
            key, result = field.split("=", 1)
            normalized_key = key.casefold()
            # Process identity is positive evidence. Explicit error/failure
            # fields are never admissible, even when their value is a benign
            # looking word, because a producer must omit them rather than
            # smuggle a failed observation through this free-form grammar.
            require(normalized_key not in failure_fields and
                    not any(fragment in normalized_key for fragment in failure_fragments),
                    f"required observation {name} failed")
            if normalized_key in result_fields:
                require(result.casefold() in success_words,
                        f"required observation {name} failed")
        process_ids = [field[4:] for field in fields if field.startswith("pid=")]
        require(len(process_ids) == 1 and re.fullmatch(r"[0-9]+", process_ids[0]) is not None
                and int(process_ids[0]) > 0,
                f"required observation {name} must identify one positive process id")
        return value
    if name in {"plugin_bundle_sha256", "loaded_module_sha256", "fixture_sha256", "rendered_output_sha256"}:
        return digest_value(value, name)
    if name == "receipt_timestamp_utc":
        timestamp_value(value)
        return value
    if name == "sample_rate":
        require(type(value) is int and value in RATES,
                f"required observation {name} must use a supported rate")
        return value
    if name == "block_size":
        require(type(value) is int and value in BLOCK_SIZES,
                f"required observation {name} must use a supported block size")
        return value
    if name == "instance_count":
        require(type(value) is int and value in INSTANCE_COUNTS,
                f"required observation {name} must use a supported instance count")
        return value
    if name == "GPU_or_CPU_path":
        return validate_path_observation(value, name)
    if name == "gpu_status_message":
        return validate_gpu_status_observation(value, name)
    if name == "grouped_instance_membership_and_sequence":
        return validate_grouped_observation(value, name, instance_count)
    if name == "fallback_eligibility_and_reason":
        return validate_eligibility_observation(value, name)
    if name == "grouped_deadline_and_fallback":
        return validate_deadline_observation(value, name)
    if name == "impulse_latency_frames":
        require(type(value) is int and value >= 0,
                f"required observation {name} must be a non-negative integer")
        return value
    if name == "sdk_pulp_vellum_archive_digests":
        return validate_sdk_archive_observation(value, name, manifest_provenance)
    raise ValueError(f"no schema for required receipt field {name}")


__all__ = [
    "A1_CONVERSION_LATENCY", "A1_LEAD_BLOCKS", "A1_MODEL_RATE", "A1_MODEL_SHA256",
    "A1_PDC", "A1_STAGE_COUNTS", "A1_STAGE_DELAY_SAMPLES", "BLOCK_SIZES", "COMMIT",
    "HEX64", "INSTANCE_COUNTS", "MAX_FUTURE_SKEW", "MAX_RECEIPT_AGE", "PINNED_FIXTURE_SHA256", "RATES", "REQUIRED_PROVENANCE",
    "REQUIRED_RECEIPT_FIELDS", "STRICT_OBSERVATIONS", "commit_value", "digest_value",
    "object_value", "observation_value", "path_name", "present", "require",
    "text_value", "timestamp_value", "validate_a1_gpu_binding",
    "validate_deadline_observation",
    "a2_worker_counts", "validate_eligibility_observation", "validate_gpu_status_observation",
    "validate_grouped_observation", "validate_path_observation",
    "validate_required_observation", "validate_sdk_archive_observation",
]
