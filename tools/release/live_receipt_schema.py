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
PINNED_FIXTURE_SHA256 = "dc83b0f90c0ee5032cd4147c20532296ec4e2d7a742dcf1ff57ce32134a52f80"
MAX_RECEIPT_AGE = timedelta(days=30)
MAX_FUTURE_SKEW = timedelta(minutes=5)

STRICT_OBSERVATIONS = {
    "load_result", "audio_render_result", "catalog_auth_persisted", "explicit_logout",
    "cpu_fallback_result", "full_tail_completed", "state_restore_after_restart",
    "no_dialog_or_error", "editor_open_and_close", "editor_rendering_separate_from_audio",
    "fresh_host_restart", "model_changes",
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
        recognized = False
        for key in ("passed", "success", "verified", "ok"):
            if key in value:
                recognized = True
                require(type(value[key]) is bool and value[key],
                        f"required observation {name} failed")
        success_words = {"ok", "pass", "passed", "success", "succeeded",
                         "verified", "complete", "completed"}
        for key in ("status", "result", "state"):
            if key in value:
                recognized = True
                state = value[key]
                require(isinstance(state, str) and state.strip().casefold() in success_words,
                        f"required observation {name} failed")
        if "error" in value:
            error = value["error"]
            require(error is False or error is None or error == "",
                    f"required observation {name} failed")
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


def _explicit_result_fields(value, name: str, *, status_is_message: bool = False) -> None:
    for key in ("passed", "success", "verified", "ok"):
        if key in value:
            require(type(value[key]) is bool and value[key],
                    f"required observation {name} failed")
    success_words = {"ok", "pass", "passed", "success", "succeeded",
                     "verified", "complete", "completed"}
    for key in ("result", "state") + (() if status_is_message else ("status",)):
        if key in value:
            state = value[key]
            require(isinstance(state, str) and state.strip().casefold() in success_words,
                    f"required observation {name} failed")
    if "error" in value:
        error = value["error"]
        require(error is False or error is None or error == "",
                f"required observation {name} failed")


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
    if isinstance(value, str):
        return value.strip().casefold()
    validate_path_observation(value, "GPU_or_CPU_path")
    return value.get("path", value.get("selected_path")).strip().casefold()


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
            segments = detail.split(" · ")
            for segment in segments:
                if segment.startswith("gpu blocks "):
                    counter = segment.removeprefix("gpu blocks ")
                    require(counter.isdigit(),
                            f"required observation {name} must use non-negative GPU block counts")
                    block_counts.append(int(counter))
                elif segment.startswith("fallback "):
                    counter = segment.removeprefix("fallback ")
                    require(counter.isdigit(),
                            f"required observation {name} must use non-negative fallback counts")
                    fallback_counts.append(int(counter))
                elif segment.startswith("cpu nam "):
                    count = segment.removeprefix("cpu nam ")
                    require(count.isdigit(),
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
            elif label == "gpu audio":
                require(not block_counts or block_counts[0] > 0,
                        f"required observation {name} GPU audio status must report delivered GPU blocks")
        elif separator and label == "cpu audio":
            engine_labels = {"gpu audio", "gpu ready", "gpu + cpu fallback",
                             "cpu fallback", "audio engine unknown"}
            for segment in detail.split(" · "):
                require(segment not in engine_labels,
                        f"required observation {name} CPU audio status has contradictory engine detail")
                require(not segment.startswith(("gpu blocks ", "fallback ", "cpu nam ", "+")),
                        f"required observation {name} CPU audio status has contradictory delivery detail")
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


def _group_identity(value, name: str, index: int) -> str:
    if type(value) is int:
        require(value > 0, f"required observation {name} entry {index} must identify an instance")
        return str(value)
    if isinstance(value, str):
        identity = value.strip()
        require(identity, f"required observation {name} entry {index} must identify an instance")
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


def validate_grouped_observation(value, name: str, instance_count: int | None = None):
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
        if all(identity.isdigit() for identity in ids):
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
        require(gpu_eligible,
                f"required observation {name} reports an ineligible GPU path")
    if has_eligible and has_gpu_eligible:
        require(eligible == gpu_eligible,
                f"required observation {name} has contradictory eligibility")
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
    pulp = value.get("pulp_sdk_archive_sha256")
    vellum = value.get("vellum_archive_sha256")
    nested_pulp = value.get("pulp", {}).get("archive_sha256") if isinstance(value.get("pulp"), dict) else None
    nested_vellum = value.get("vellum", {}).get("archive_sha256") if isinstance(value.get("vellum"), dict) else None
    if pulp is not None and nested_pulp is not None:
        require(pulp == nested_pulp, f"required observation {name} has contradictory Pulp digests")
    if vellum is not None and nested_vellum is not None:
        require(vellum == nested_vellum, f"required observation {name} has contradictory Vellum digests")
    pulp = pulp if pulp is not None else nested_pulp
    vellum = vellum if vellum is not None else nested_vellum
    require(pulp is not None and vellum is not None,
            f"required observation {name} must include Pulp and Vellum archive digests")
    require(digest_value(pulp, f"{name}.pulp_sdk_archive_sha256")
            == manifest_provenance["pulp_sdk_archive_sha256"],
            f"required observation {name} Pulp archive digest does not match manifest")
    require(digest_value(vellum, f"{name}.vellum_archive_sha256")
            == manifest_provenance["vellum_archive_sha256"],
            f"required observation {name} Vellum archive digest does not match manifest")
    return value


def validate_required_observation(value, name: str, manifest_provenance: dict,
                                  instance_count: int | None = None):
    require(name in REQUIRED_RECEIPT_FIELDS, f"unsupported required receipt field {name}")
    if name in STRICT_OBSERVATIONS:
        return observation_value(value, name, strict=True)
    if name in {"host_version_and_build", "plugin_format_and_path", "loaded_module_identity"}:
        require(isinstance(value, dict), f"required observation {name} must be an object")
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
        process_ids = re.findall(r"\bpid=(\d+)(?![0-9A-Za-z_.-])", value)
        require(len(process_ids) == 1 and int(process_ids[0]) > 0,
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
    "BLOCK_SIZES", "COMMIT", "HEX64", "INSTANCE_COUNTS", "MAX_FUTURE_SKEW",
    "MAX_RECEIPT_AGE", "PINNED_FIXTURE_SHA256", "RATES", "REQUIRED_PROVENANCE",
    "REQUIRED_RECEIPT_FIELDS", "STRICT_OBSERVATIONS", "commit_value", "digest_value",
    "object_value", "observation_value", "path_name", "present", "require",
    "text_value", "timestamp_value", "validate_deadline_observation",
    "validate_eligibility_observation", "validate_gpu_status_observation",
    "validate_grouped_observation", "validate_path_observation",
    "validate_required_observation", "validate_sdk_archive_observation",
]
