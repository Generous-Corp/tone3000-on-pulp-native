"""What one release cell observed on A2 Lite and then on A2 Full.

A host shows the plug-in's status line, a tier button and, in some hosts, a
recording. These observations say that each tier ran on the GPU in that cell.
They are not timing evidence.
"""
from __future__ import annotations

from datetime import datetime, timezone
import hashlib
import math
from pathlib import Path
import re

from live_media import is_image, is_recording, lacks_padding
from live_receipt_schema import (A1_CONVERSION_LATENCY, MAX_FUTURE_SKEW, MAX_RECEIPT_AGE, _group_identity, digest_value, object_value, require, text_value,
                                 timestamp_value, validate_a1_gpu_binding)
import live_a2_evidence as private

MEDIA_LIMIT = 512 * private.MIB

TIERS = ("A2Lite", "A2Full")  # the order in which a cell observes them
SAMPLES = ("play_start", "play_end", "restart_start", "restart_end")
PLAY_SECONDS = 30
MAX_TOLERANCE_DBFS = -95.0
# Copies of the app are observed together: one sample name falls within this span.
SAMPLE_SPREAD_SECONDS = 10
TIER_FIELDS = {"tier", "result", "model_sha256", "model_id", "restart", "instances", "audio",
               "impulse_latency_frames"}
INSTANCE_FIELDS = {"index", "instance_id", "tier_screenshot", *SAMPLES}
OTHER_PROGRAM = "Another app is using A2 GPU audio. Using CPU."  # Full Audio Stats prints no shorter form
COUNT = r"(?:0|[1-9][0-9]*)"  # as the plug-in prints a number
_BUSY = re.escape(OTHER_PROGRAM)
# The two full Audio Stats lines of a copy that another program keeps off the GPU.
CPU_STATUS = (rf"CPU audio · GPU preferred · {_BUSY}",
              rf"CPU fallback · GPU blocks 0 · Fallback {COUNT}(?: · CPU NAM {COUNT})?"
              rf" · {_BUSY} · \+{COUNT} samples")
# The full Audio Stats line of a build without A2 approvals, by the GPU setting. The label and
# "GPU preferred" are in native/src/GpuStatusText.hpp, the reason ("no_record") in A2GpuStatus.hpp.
_NO_RECORD = "No A2 GPU calibration was found for this Mac. Using CPU."
CPU_RELEASE_STATUS = {False: f"CPU audio · {_NO_RECORD}", True: f"CPU audio · GPU preferred · {_NO_RECORD}"}
A1_FIELDS = {"result", "a1_gpu_binding", "play_start", "play_end", "audio"}
A1_STATUS = re.compile(r"GPU audio · GPU blocks ([1-9][0-9]*) · Fallback 0 · \+[1-9][0-9]* samples")
# The full Audio Stats line of one A2 stage on the plug-in's own worker (verifier: a2_status).
STATUS = (rf" · GPU blocks ({COUNT}) · Fallback ({COUNT})"
          r" · A2 workers realtime 1 · SDK fallback 0 · \+{added} samples")

IMAGES = (is_image, "a whole PNG image")
RECORDINGS = (is_recording, "a PCM or float WAV recording with audio in it")


def _file(value, name, kinds):
    """Read a named file once, match its pin and check that it is what it stands for."""
    value = object_value(value, name)
    require(set(value) == {"path", "sha256"}, f"{name} needs exactly a path and a SHA-256")
    pin = digest_value(value["sha256"], f"{name} SHA-256")
    path = Path(text_value(value["path"], f"{name} path"))
    data = private.read_input(path, MEDIA_LIMIT, "live media")
    require(data and hashlib.sha256(data).hexdigest() == pin, f"{name} differs from its SHA-256")
    whole, wanted = kinds
    require(not (whole is is_recording and lacks_padding(data)),
            f"{name}: padding byte missing; bounce in stereo or 32-bit float")
    require(whole(data), f"{name} is not {wanted}")
    return pin


def _sample(value, name, labels, added):
    value = object_value(value, name)
    require(set(value) == {"utc", "text", "screenshot"}, f"expected exact fields in {name}")
    found = re.fullmatch(f"(?:{labels}){STATUS.format(added=added)}", text_value(value["text"], f"{name} text"))
    require(found, f"{name} does not show A2 audio on the GPU: {value['text']}")
    # The plug-in says "GPU selected" from a stream's first CPU block on, and "GPU audio" only before it.
    require(value["text"].startswith("GPU selected") == (found[2] != "0"),
            f"{name} shows a label and a fallback count the plug-in never prints together: {value['text']}")
    # The plug-in names the GPU only after a block has come back from it.
    require(int(found[1]) > 0, f"{name} claims the GPU before any GPU block: {value['text']}")
    return (timestamp_value(value["utc"]), int(found[1]), int(found[2]),
            _file(value["screenshot"], f"{name} screenshot", IMAGES))


def _audio(value, tier, host):
    value = object_value(value, f"{tier} audio")
    if value.get("method") == "ear":
        require(set(value) == {"method", "no_audible_fault"} and value["no_audible_fault"] is True,
                f"{tier} needs a listener who heard no fault")
        return None, None
    require(value.get("method") == "cpu_reference" and host != "standalone",
            f"{tier} needs a CPU reference comparison from a recording host, or a listener")
    require(set(value) == {"method", "capture", "reference", "residual_dbfs", "tolerance_dbfs"},
            f"expected exact {tier} comparison fields")
    residual, tolerance = value["residual_dbfs"], value["tolerance_dbfs"]
    require(all(type(item) in (int, float) and math.isfinite(item) for item in (residual, tolerance))
            and residual <= tolerance <= MAX_TOLERANCE_DBFS,
            f"{tier} differs from the CPU reference beyond the stated tolerance")
    capture = _file(value["capture"], f"{tier} capture", RECORDINGS)
    reference = _file(value["reference"], f"{tier} reference", RECORDINGS)
    require(capture != reference, f"{tier} compares one file with itself")
    return capture, reference


def _cpu_sample(value, name, line=None):
    """A copy that plays A2 on the CPU says why and delivers no GPU block."""
    value = object_value(value, name)
    require(set(value) == {"utc", "text", "screenshot"}, f"expected exact fields in {name}")
    text = text_value(value["text"], f"{name} text")
    if line is not None:
        require(text == line, f"{name} does not show A2 on the CPU at this GPU setting: {text}")
    else:
        require(any(re.fullmatch(form, text) for form in CPU_STATUS),
                f"{name} does not show that another program uses the GPU: {text}")
    return (timestamp_value(value["utc"]), None, None, _file(value["screenshot"], f"{name} screenshot", IMAGES))


def check_tiers(receipt, *, created: datetime, added: int, model_sha256: str, model_ids: dict,
                gpu_instances: int, instance_ids: list, cpu_line: str | None = None):
    """Refuse a missing, failed, copied or swapped tier.

    instance_ids are the cell's grouped instance identities in playback order.
    Return the status screenshot digests and the tier button screenshot digests.
    """
    tiers = object_value(receipt.get("tier_observations"), "tier_observations")
    require(set(tiers) == set(TIERS), "a release cell needs exactly the A2Lite and A2Full observations")
    host, count = receipt["host"], receipt["instance_count"]
    # Copies of the app, at most one of which gets the GPU.
    separate = host == "standalone" and count > 1
    previous_end, latest = created - MAX_FUTURE_SKEW, timestamp_value(receipt["receipt_timestamp_utc"])
    screenshots, buttons, captures, references, last_text = set(), set(), [], set(), None
    copies = None  # process ids of the app copies, by instance, fixed by the first tier
    for tier in TIERS:
        row = object_value(tiers[tier], tier)
        require(row.get("result") == ("gpu" if cpu_line is None else "cpu"),
                f"the cell fails on this Mac: {tier} was {row.get('result')}: {row.get('reason', 'no reason recorded')}")
        # On the CPU nobody measures an impulse. The A2 CPU sound check compares the reported delay
        # of VST3, CLAP and AU. It does not cover AAX, so there the tier records what Pro Tools shows.
        fields = TIER_FIELDS if cpu_line is None else TIER_FIELDS - {"impulse_latency_frames"}
        if cpu_line is not None and host == "pro_tools":
            fields |= {"reported_latency_samples"}
        require(set(row) == fields, f"expected exact {tier} observation fields")
        require(row["tier"] == tier and row["model_id"] == model_ids[tier]
                and row["model_sha256"] == model_sha256, f"{tier} observation names another tier or model")
        require(row["restart"] == ("audio_device" if host == "standalone" else "transport"),
                f"{tier} needs a stop and restart of the host transport")
        if "reported_latency_samples" in fields:
            reported, wanted = row["reported_latency_samples"], A1_CONVERSION_LATENCY[receipt["sample_rate"]]
            require(type(reported) is int and reported == wanted,
                    f"{tier} must report {wanted} samples of delay: A2 on the CPU adds none")
        if "impulse_latency_frames" in fields:
            impulse = row["impulse_latency_frames"]
            require(type(impulse) is int and impulse >= 0,
                    f"{tier} needs the measured impulse latency as a whole number of frames")
        instances = row["instances"]
        require(isinstance(instances, list) and len(instances) == count,
                f"{tier} needs one observation for each of the {count} instances")
        shown = {name: set() for name in ("tier_screenshot", *SAMPLES)}
        on_gpu = {name: [] for name in SAMPLES}
        ends, processes, rows = [], [], []
        for index, instance in enumerate(instances, 1):
            instance = object_value(instance, f"{tier} instance {index}")
            fields = INSTANCE_FIELDS | ({"process_id"} if separate else set())
            require(set(instance) == fields and type(instance["index"]) is int and instance["index"] == index,
                    f"expected exact {tier} instance {index} fields")
            require(_group_identity(instance["instance_id"], f"{tier} instance_id", index) == instance_ids[index - 1],
                    f"{tier} instance {index} is not the cell's grouped instance {instance_ids[index - 1]}")
            if separate:
                require(type(instance["process_id"]) is int and instance["process_id"] > 0,
                        f"{tier} instance {index} needs the process id of its copy of the app")
                processes.append(instance["process_id"])
            shown["tier_screenshot"].add(_file(instance["tier_screenshot"], f"{tier} tier screenshot", IMAGES))
            samples = {}
            for name in SAMPLES:
                label = f"{tier} instance {index} {name}"
                # After a restart an earlier fallback makes the line read "GPU selected".
                labels = "GPU audio" if name.startswith("play") else "GPU audio|GPU selected"
                text = str(object_value(instance[name], label).get("text"))
                if cpu_line is not None:
                    samples[name] = _cpu_sample(instance[name], label, cpu_line)
                elif separate and text.startswith("CPU "):
                    samples[name] = _cpu_sample(instance[name], label)
                else:
                    samples[name] = _sample(instance[name], label, labels, added)
                    on_gpu[name].append(index)
                shown[name].add(samples[name][3])
            rows.append(samples)
            ends.append(samples[SAMPLES[-1]][0])
        if separate:
            require(len(set(processes)) == count, f"{tier} needs {count} separate copies of the app")
            require(receipt["loaded_module_identity"]["process_id"] in processes,
                    f"{tier} observes none of the cell's recorded app process")
            require(copies is None or copies == processes, "A2Lite and A2Full observe different copies of the app")
            copies = processes
            for name in SAMPLES:
                times = [samples[name][0] for samples in rows]
                require((max(times) - min(times)).total_seconds() <= SAMPLE_SPREAD_SECONDS,
                        f"{tier} {name} of the {count} copies is not one observation window")
        # Instances in one host must also play at the same time, or four never ran together.
        for first, second in (SAMPLES[:2], SAMPLES[2:]):
            together = min(s[second][0] for s in rows) - max(s[first][0] for s in rows)
            require(count == 1 or together.total_seconds() >= PLAY_SECONDS,
                    f"{tier} needs {PLAY_SECONDS} seconds with all {count} {'copies' if separate else 'instances'} playing")
        for first, second in (SAMPLES[:2], SAMPLES[2:]):
            require(len(on_gpu[first]) == gpu_instances and on_gpu[first] == on_gpu[second],
                    f"{tier} needs exactly {gpu_instances} of {count} instances on the GPU "
                    f"from {first} to {second}")
        for index, samples in enumerate(rows, 1):
            times = [samples[name][0] for name in SAMPLES]
            # A new receipt cannot make an old observation recent.
            require(times[0] >= datetime.now(timezone.utc) - MAX_RECEIPT_AGE,
                    f"{tier} samples are older than the observation window")
            require(previous_end < times[0] < times[1] < times[2] < times[3] <= latest,
                    f"{tier} samples are out of order; observe Lite, then switch to Full")
            for first, second in (SAMPLES[:2], SAMPLES[2:]):
                start, end = samples[first], samples[second]
                require((end[0] - start[0]).total_seconds() >= PLAY_SECONDS,
                        f"{tier} needs {PLAY_SECONDS} seconds of play between {first} and {second}")
                if start[1] is not None:
                    require(end[1] > start[1] and end[2] == start[2],
                            f"{tier} needs more GPU blocks and no new fallback between {first} and {second}")
        last_text = instances[0 if cpu_line is not None else on_gpu["play_end"][0] - 1]["play_end"]["text"]
        previous_end = max(ends)
        # One screen capture may show several instances, never two moments or two tiers.
        for digests in shown.values():
            require(not screenshots & digests, f"{tier} reuses a screenshot")
            screenshots |= digests
        buttons |= shown["tier_screenshot"]
        capture, reference = _audio(row["audio"], tier, host)
        captures.append(capture)
        references.add(reference)
    require(captures[0] is None or captures[0] != captures[1], "Lite and Full name the same recording")
    require(not set(captures) & (references - {None}), "one tier's live recording is the other's CPU reference")
    status = receipt["gpu_status_message"]
    if isinstance(status, dict):
        status = status.get("message", status.get("status"))
    require(status == last_text, "the cell status differs from its A2Full play_end status")
    # Two honest cells can show byte-identical crops of one selected button, so
    # only status screenshots, which carry counters, are compared across cells.
    if "a1_gpu_observation" in receipt:
        shots, capture, reference = _check_a1(receipt, previous_end, latest)
        require(not screenshots & shots, "the A1 observation reuses a screenshot")
        require((capture is None or capture not in captures and capture not in references)
                and (reference is None or reference not in captures), "the A1 observation reuses a recording")
        screenshots |= shots
        captures.append(capture)
        references.add(reference)
    return screenshots - buttons, buttons, set(captures) - {None}, references - {None}


def _check_a1(receipt, previous_end, latest):
    """After Lite and Full on the CPU, the same instance plays the pinned A1 model on the GPU."""
    row = object_value(receipt["a1_gpu_observation"], "a1_gpu_observation")
    require(set(row) == A1_FIELDS and row["result"] == "gpu", "expected one exact A1 observation on the GPU")
    samples = []
    for name in ("play_start", "play_end"):
        sample = object_value(row[name], f"A1 {name}")
        require(set(sample) == {"utc", "text", "screenshot"}, f"expected exact fields in A1 {name}")
        text = text_value(sample["text"], f"A1 {name} text")
        found = A1_STATUS.fullmatch(text)
        require(found, f"A1 {name} does not show uninterrupted A1 audio on the GPU: {text}")
        validate_a1_gpu_binding(row["a1_gpu_binding"], receipt["sample_rate"], text)
        require(row["a1_gpu_binding"]["stage_count"] == 1, "the A1 observation needs one A1 model")
        samples.append((timestamp_value(sample["utc"]), int(found[1]),
                        _file(sample["screenshot"], f"A1 {name} screenshot", IMAGES)))
    (start, before, first), (end, after, second) = samples
    require(previous_end < start < end <= latest, "A1 samples are out of order; observe A1 after A2 Full")
    require((end - start).total_seconds() >= PLAY_SECONDS, f"A1 needs {PLAY_SECONDS} seconds of play")
    require(after > before and first != second, "A1 needs more GPU blocks and a new screenshot at play_end")
    return {first, second}, *_audio(row["audio"], "A1", receipt["host"])
