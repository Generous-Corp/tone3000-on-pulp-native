#!/usr/bin/env python3
"""Reproducible CPU/A1-GPU host matrix for the native TONE3000 renderer.

Each cell runs CPU, GPU, GPU, CPU in fresh processes. The two same-mode runs
are the A/A control. The first CPU/GPU pair supplies the residual comparison.
The renderer's paced log and nanosecond timing file provide deadline and p95
callback measurements without adding timing work to the audio process.
"""

import argparse
import hashlib
import json
import math
import os
import re
import runpy
import statistics
import tempfile
import subprocess
import wave
from pathlib import Path

PARITY = runpy.run_path(str(Path(__file__).with_name("check-gpu-parity.py")))
aligned_residual = PARITY["aligned_residual"]
EXPECTED_INPUT_SHA256 = "dc83b0f90c0ee5032cd4147c20532296ec4e2d7a742dcf1ff57ce32134a52f80"
EXPECTED_A1_SHA256 = "ceb53469a19ce278e2235da982ae676cb8d5451a8de22a7ecc7a2617d07224d1"


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def executable_identity(path):
    resolved = path.resolve()
    stat = resolved.stat()
    return (stat.st_dev, stat.st_ino, stat.st_size, sha256(resolved))


def frame_time_ns(frame):
    # Match frameTime's duration_cast from double seconds to steady_clock nanoseconds.
    return int(frame / 48000.0 * 1_000_000_000)


def percentile(values, fraction):
    ordered = sorted(values)
    if len(ordered) == 1:
        return ordered[0]
    position = (len(ordered) - 1) * fraction
    lower = math.floor(position)
    upper = math.ceil(position)
    return ordered[lower] + (ordered[upper] - ordered[lower]) * (position - lower)


def _mode_runs(cell, mode):
    return [run for run in cell["runs"] if run["mode"] == mode]


def _median_run_value(runs, key):
    return statistics.median(run[key] for run in runs)


def _runtime_gate_passed(runs):
    return all(
        run["deadline_misses"] == 0
        and run["callback_overruns"] == 0
        and run["max_completion_lateness_ns"] == 0
        and run["fallback_blocks"] == 0
        and run["recovery_reason"] == 0
        for run in runs
    )


def classify_workload(cell, frame_count):
    """Return a conservative, machine-readable CPU/GPU workload decision.

    The decision is deliberately narrower than a general realtime claim. It
    only considers this passed A1 48 kHz paced-host cell, and it refuses to
    call a lower callback p95 an efficiency win when aggregate process CPU is
    higher. Model sharing is not measured by this runner and is called out as
    such in every result.
    """
    cpu_runs = _mode_runs(cell, "cpu")
    gpu_runs = _mode_runs(cell, "gpu")
    cpu_cpu = _median_run_value(cpu_runs, "render_process_cpu_us")
    gpu_cpu = _median_run_value(gpu_runs, "render_process_cpu_us")
    cpu_rss = _median_run_value(cpu_runs, "process_peak_rss_bytes")
    gpu_rss = _median_run_value(gpu_runs, "process_peak_rss_bytes")
    cpu_p95 = _median_run_value(cpu_runs, "callback_p95_us")
    gpu_p95 = _median_run_value(gpu_runs, "callback_p95_us")
    cpu_p99 = _median_run_value(cpu_runs, "callback_p99_us")
    gpu_p99 = _median_run_value(gpu_runs, "callback_p99_us")
    cpu_max = _median_run_value(cpu_runs, "callback_max_us")
    gpu_max = _median_run_value(gpu_runs, "callback_max_us")
    cpu_ok = _runtime_gate_passed(cpu_runs)
    gpu_ok = _runtime_gate_passed(gpu_runs)
    gpu_execution_times = [run.get("gpu_execution_time_us") for run in gpu_runs]
    gpu_execution_measured = all(isinstance(value, int) and value > 0 for value in gpu_execution_times)
    audio_ok = (
        cell["cpu_a_a"]
        and cell["gpu_a_a"]
        and cell["residual_samples_above_-95_dbfs"] == 0
        and cell["residual_compared_frames"] == frame_count - 384
    )
    cpu_latency = max(run["total_latency_samples"] for run in cpu_runs)
    gpu_latency = max(run["total_latency_samples"] for run in gpu_runs)
    added_latency = gpu_latency - cpu_latency
    reasons = []
    if not audio_ok:
        reasons.append("audio_residual_or_AA_gate_failed")
    if not cpu_ok:
        reasons.append("cpu_baseline_failed_realtime_gate")
    if not gpu_ok:
        reasons.append("gpu_failed_realtime_gate_or_used_fallback")
    if added_latency > 384:
        reasons.append("gpu_added_latency_exceeds_384_sample_contract")
    if not gpu_execution_measured:
        reasons.append("gpu_execution_time_unmeasured")

    if audio_ok and cpu_ok and gpu_ok and added_latency <= 384 and gpu_execution_measured:
        if gpu_cpu < cpu_cpu:
            decision = "GPU useful"
            reasons.append("lower_aggregate_process_cpu")
        elif gpu_p95 < cpu_p95:
            decision = "inconclusive"
            reasons.append("lower_callback_p95_but_no_aggregate_process_cpu_win")
        else:
            decision = "GPU not useful"
            reasons.append("no_aggregate_process_cpu_or_callback_p95_win")
    elif cpu_ok and not gpu_ok:
        decision = "GPU not useful"
    else:
        decision = "inconclusive"

    if gpu_cpu > cpu_cpu:
        reasons.append("higher_aggregate_process_cpu")
    if (gpu_p95 < cpu_p95 and gpu_cpu >= cpu_cpu and
            "lower_callback_p95_but_no_aggregate_process_cpu_win" not in reasons):
        reasons.append("lower_callback_p95_but_no_aggregate_process_cpu_win")
    if gpu_rss > cpu_rss:
        reasons.append("higher_process_peak_rss")
    if added_latency > 0:
        reasons.append(f"added_latency_samples={added_latency}")

    return {
        "decision": decision,
        "reasons": reasons,
        "evidence_scope": "paced-headless A1 WaveNet at 48 kHz",
        "realtime_claim": False,
        "a2_claim": False,
        "gpu_execution_time_us": (statistics.median(gpu_execution_times)
                                   if gpu_execution_measured else None),
        "model_load_count": None,
        "model_sharing": "unmeasured",
        "stable_run_duration_seconds": frame_count / 48000.0,
        "cpu": {
            "median_process_cpu_us": cpu_cpu,
            "median_process_peak_rss_bytes": cpu_rss,
            "median_callback_p95_us": cpu_p95,
            "median_callback_p99_us": cpu_p99,
            "median_callback_max_us": cpu_max,
            "runtime_gate_passed": cpu_ok,
        },
        "gpu": {
            "median_process_cpu_us": gpu_cpu,
            "median_process_peak_rss_bytes": gpu_rss,
            "median_callback_p95_us": gpu_p95,
            "median_callback_p99_us": gpu_p99,
            "median_callback_max_us": gpu_max,
            "runtime_gate_passed": gpu_ok,
        },
        "delta": {
            "process_cpu_us": gpu_cpu - cpu_cpu,
            "process_peak_rss_bytes": gpu_rss - cpu_rss,
            "callback_p95_us": gpu_p95 - cpu_p95,
            "callback_p99_us": gpu_p99 - cpu_p99,
            "callback_max_us": gpu_max - cpu_max,
            "added_latency_samples": added_latency,
        },
    }


def validate_a1_model(path):
    try:
        descriptor = json.loads(path.read_text())
    except (OSError, json.JSONDecodeError) as error:
        raise SystemExit(f"model is not readable JSON: {path} ({error})")
    architecture = descriptor.get("architecture")
    version = descriptor.get("version", "")
    sample_rate = descriptor.get("sample_rate", 48000.0)
    if architecture != "WaveNet" or not version.startswith("0.5."):
        raise SystemExit(
            f"matrix requires a compatible A1 WaveNet model, got {architecture} {version}"
        )
    if sample_rate != 48000.0:
        raise SystemExit(f"matrix requires a 48 kHz model, got {sample_rate} Hz")
    digest = sha256(path)
    if digest != EXPECTED_A1_SHA256:
        raise SystemExit(f"matrix requires the pinned A1 fixture {EXPECTED_A1_SHA256}, got {digest}")


def validate_stereo_48k_input(path):
    try:
        with wave.open(str(path), "rb") as audio:
            channels = audio.getnchannels()
            rate = audio.getframerate()
            frames = audio.getnframes()
    except (OSError, wave.Error) as error:
        raise SystemExit(f"input is not a readable WAV: {path} ({error})")
    if channels != 2 or rate != 48000 or frames == 0:
        raise SystemExit(
            f"matrix requires non-empty stereo 48 kHz WAV input, got "
            f"channels={channels} rate={rate} frames={frames}"
        )
    digest = sha256(path)
    if digest != EXPECTED_INPUT_SHA256:
        raise SystemExit(f"matrix requires the pinned stereo fixture {EXPECTED_INPUT_SHA256}, got {digest}")
    return frames


def reports(text, key, pattern, stem, count=1):
    # Count candidates first so a malformed duplicate can't hide behind a valid row.
    rows = [row for row in text.splitlines() if re.match(rf"^\s*{key}\b", row)]
    matches = [re.fullmatch(pattern, row, re.ASCII) for row in rows]
    if len(matches) != count or not all(matches):
        raise SystemExit(f"expected {count} valid {key} reports: {stem}")
    return [tuple(map(int, match.groups())) for match in matches]


def run_case(host, model, input_path, directory, instances, block, mode, trial, frames,
             bound_host_identity):
    stem = directory / f"{instances}inst-{block}frames-{mode}-{trial}"
    deadline_path = stem.with_suffix(".deadline")
    metrics_path = stem.with_suffix(".metrics.json")
    for path in (stem.with_suffix(".wav"), stem.with_suffix(".ns"), stem.with_suffix(".log"),
                 deadline_path, metrics_path):
        path.unlink(missing_ok=True)
    for lane in range(2, instances + 1):
        (Path(f"{stem}-lane-{lane}.wav")).unlink(missing_ok=True)
    command = [str(host), str(model), str(input_path), str(stem.with_suffix(".wav")),
               str(stem.with_suffix(".ns")), "--block", str(block), "--pace", "on",
               "--instances", str(instances), "--deadline-telemetry", str(deadline_path),
               "--metrics", str(metrics_path)]
    if instances > 1:
        command += ["--lane-output-prefix", str(stem) + "-lane"]
    if mode == "gpu":
        command += ["--gpu", "on"]
    pre_bind_identity = executable_identity(host)
    if pre_bind_identity != bound_host_identity:
        raise SystemExit(f"renderer executable changed before bind: {host}")
    # A paced renderer starts Perfetto when it sees a trace destination.
    # Diagnostic captures belong in a separate run from these timings.
    environment = os.environ.copy()
    environment.pop("PULP_TRACE_PATH", None)
    with stem.with_suffix(".log").open("w") as log:
        try:
            subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=True,
                           timeout=300, env=environment)
        finally:
            post_bind_identity = executable_identity(host)
            if post_bind_identity != pre_bind_identity:
                raise SystemExit(f"renderer executable changed after bind: {host}")
    try:
        metrics = json.loads(metrics_path.read_text())
    except (OSError, json.JSONDecodeError) as error:
        raise SystemExit(f"invalid process metrics: {metrics_path} ({error})")
    if not isinstance(metrics, dict):
        raise SystemExit(f"invalid process metrics object: {metrics_path}")
    metric_fields = ("render_process_cpu_us", "prerender_rss_bytes",
                     "postrender_rss_bytes", "process_peak_rss_bytes")
    if any(field not in metrics or isinstance(metrics[field], bool) or
           not isinstance(metrics[field], int) or metrics[field] <= 0
           for field in metric_fields):
        raise SystemExit(f"missing or invalid process metrics (positive integers required): {metrics_path}")
    gpu_execution_time = metrics.get("gpu_execution_time_us") if mode == "gpu" else None
    if gpu_execution_time is not None and (
            isinstance(gpu_execution_time, bool) or not isinstance(gpu_execution_time, int)
            or gpu_execution_time <= 0):
        raise SystemExit(f"invalid GPU execution metric: {metrics_path}")
    timing_path = stem.with_suffix(".ns")
    if not timing_path.is_file():
        raise SystemExit(f"renderer did not produce timing telemetry: {timing_path}")
    values = timing_path.read_text().splitlines()
    if len(values) != (frames + block - 1) // block or any(
            not re.fullmatch(r"[0-9]+", value) for value in values):
        raise SystemExit(f"invalid callback timings or count: {timing_path}")
    durations = [int(value) for value in values]
    if not all(durations):
        raise SystemExit(f"invalid callback timing: zero duration in {timing_path}")
    deadline_values = deadline_path.read_text().splitlines() if deadline_path.is_file() else []
    deadline_pattern = r"([0-9]+) ([0-9]+) ([0-9]+) (-?[0-9]+)"
    deadline_matches = [re.fullmatch(deadline_pattern, value, re.ASCII) for value in deadline_values]
    if len(deadline_matches) != len(durations) or not all(deadline_matches):
        raise SystemExit(f"invalid callback deadline telemetry or count: {deadline_path}")
    deadlines = [tuple(map(int, match.groups())) for match in deadline_matches]
    for index, (reported_duration, start_delay, budget, slack) in enumerate(deadlines):
        start = index * block
        end = min(start + block, frames)
        if durations[index] * 48000 > (end - start) * 1_000_000_000:
            raise SystemExit(f"callback duration exceeds its frame budget: {stem}")
        expected_budget = frame_time_ns(end) - frame_time_ns(start)
        if (reported_duration != durations[index] or budget != expected_budget or
                slack != budget - start_delay - reported_duration):
            raise SystemExit(f"callback deadline telemetry disagrees at {stem} callback {index}")
    timings = [t / 1000 for t in durations]
    log_text = stem.with_suffix(".log").read_text()
    (rate, latency, stages, reference), = reports(
        log_text, "host_rate",
        r"host_rate=(\d+) total_latency_samples=(\d+) gpu_stages=(\d+) reference_chain_delay=(\d+)", stem)
    expected_stages = int(mode == "gpu")
    if (rate, latency, stages, reference) != (48000, 384 * expected_stages, expected_stages, 0):
        raise SystemExit(f"unexpected rate, latency or stage count: {stem}")
    (misses, max_callback_start_delay_ns, max_completion_lateness_ns), = reports(
        log_text, "scheduled_deadline_misses",
        r"scheduled_deadline_misses=([0-9]+) max_callback_start_delay_ns=([0-9]+) "
        r"max_completion_lateness_ns=([0-9]+)", stem)
    if max_callback_start_delay_ns != max(row[1] for row in deadlines):
        raise SystemExit(f"maximum callback start delay disagrees with deadline telemetry: {stem}")
    # The renderer already subtracted start delay when computing slack.
    # A callback finishing exactly at its deadline has zero slack and is on time.
    missed = sum(row[3] < 0 for row in deadlines)
    worst_lateness = max(0, -min(row[3] for row in deadlines))
    if (misses, max_completion_lateness_ns) != (missed, worst_lateness):
        raise SystemExit(f"callback completion reports disagree with deadline telemetry: {stem}")
    delivery = reports(
        log_text, "gpu_blocks", r"gpu_blocks=(\d+) fallback_blocks=(\d+) completed_blocks=(\d+) "
        r"recovery_reason=(\d+) added_latency_samples=(\d+)", stem, expected_stages)
    delivered, fallback, completed, recovery, added = delivery[0] if delivery else (0,) * 5
    # GpuNam submits each complete 128-frame quantum. The transport primes
    # two quanta before the first delivery. The third quantum of latency
    # belongs to the sample adapter, not to another transport submission.
    due = max(0, frames // 128 - 2)
    if expected_stages and (not due or delivered != due or not delivered <= completed <= frames // 128
                            or fallback or recovery or added != latency):
        raise SystemExit(f"GPU delivery gate failed: {stem}")
    (callback_overruns,), = reports(
        log_text, "callback_overruns", r"callback_overruns=(\d+)", stem)
    aggregates = reports(
        log_text, "instances", r"instances=(\d+) gpu_instances=(\d+) total_gpu_blocks=(\d+) "
        r"total_fallback_blocks=(\d+) callback_overruns=(\d+)", stem, int(instances > 1))
    aggregate = aggregates[0] if aggregates else (None,) * 5
    if aggregate[4] is not None and aggregate[4] != callback_overruns:
        raise SystemExit(f"callback overrun reports disagree: {stem}")
    instance_gpu = reports(
        log_text, "instance_gpu", r"instance_gpu index=(\d+) stages=(\d+) blocks=(\d+) fallback=(\d+)",
        stem, instances if instances > 1 else 0)
    if instances > 1:
        total = sum(row[2] for row in instance_gpu)
        if aggregate[:4] != (instances, instances * expected_stages, total, 0):
            raise SystemExit(f"inconsistent aggregate telemetry: {stem}")
        if instance_gpu[0][2] != delivered:
            raise SystemExit(f"inconsistent primary instance telemetry: {stem}")
        for i, (index, stages, blocks, failures) in enumerate(instance_gpu):
            if (index != i or stages != expected_stages or blocks != delivered or
                    failures):
                raise SystemExit(f"inconsistent telemetry for instance {i}: {stem}")
    return {
        "mode": mode,
        "trial": trial,
        "wav": str(stem.with_suffix(".wav")),
        "sha256": sha256(stem.with_suffix(".wav")),
        "callback_p95_us": percentile(timings, .95),
        "callback_p99_us": percentile(timings, .99),
        "callback_max_us": max(timings),
        "host_rate": rate, "total_latency_samples": latency,
        "deadline_misses": misses,
        "max_callback_start_delay_ns": max_callback_start_delay_ns,
        "max_completion_lateness_ns": max_completion_lateness_ns,
        "minimum_callback_slack_ns": min(row[3] for row in deadlines),
        "callback_overruns": callback_overruns,
        "aggregate_instances": aggregate[0],
        "aggregate_gpu_instances": aggregate[1],
        "aggregate_gpu_blocks": aggregate[2],
        "aggregate_fallback_blocks": aggregate[3],
        "instance_gpu": instance_gpu,
        "gpu_blocks": delivered,
        "completed_blocks": completed,
        "recovery_reason": recovery,
        "fallback_blocks": fallback,
        "gpu_execution_time_us": gpu_execution_time,
        "render_process_cpu_us": metrics["render_process_cpu_us"],
        "prerender_rss_bytes": metrics["prerender_rss_bytes"],
        "postrender_rss_bytes": metrics["postrender_rss_bytes"],
        "process_peak_rss_bytes": metrics["process_peak_rss_bytes"],
        "log": str(stem.with_suffix(".log")),
        "lane_prefix": str(stem) + "-lane",
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("host", type=Path)
    parser.add_argument("model", type=Path)
    parser.add_argument("input", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--instances", nargs="+", type=int, default=[1, 4])
    parser.add_argument("--blocks", nargs="+", type=int, default=[32, 64, 128])
    args = parser.parse_args()
    if set(args.instances) != {1, 4} or set(args.blocks) != {32, 64, 128}:
        parser.error("the release matrix requires instances 1 and 4 with blocks 32, 64 and 128")
    args.output.mkdir(parents=True, exist_ok=True)
    (args.output / "summary.json").unlink(missing_ok=True)
    for path in (args.host, args.model, args.input):
        if not path.is_file():
            parser.error(f"missing input: {path}")
    host = args.host.resolve()
    with tempfile.TemporaryDirectory(prefix="tone3000-matrix-") as private_directory:
        private = Path(private_directory)
        snapshot_model = private / "model.nam"
        snapshot_input = private / "input.wav"
        snapshot_model.write_bytes(args.model.read_bytes())
        snapshot_input.write_bytes(args.input.read_bytes())
        return run_matrix(host, snapshot_model, snapshot_input, args.output)


def run_matrix(host, snapshot_model, snapshot_input, output):
    validate_a1_model(snapshot_model)
    frames = validate_stereo_48k_input(snapshot_input)
    bound_host_identity = executable_identity(host)
    host_uname = os.uname()
    summary = {"schema_version": 2,
               "evidence": {"class": "paced-headless-diagnostic",
                            "realtime_claim": False,
                            "a2_claim": False,
                            "model_family": "A1 WaveNet",
                            "sample_rate_hz": 48000,
                            "model_sharing": "unmeasured",
                            "source_commit": os.environ.get("T3K_SOURCE_COMMIT"),
                            "host_platform": f"{host_uname.sysname} {host_uname.release}",
                            "host_machine": host_uname.machine},
               "settings": {"instances": [1, 4], "blocks": [32, 64, 128],
                             "alternation": ["cpu", "gpu", "gpu", "cpu"],
                             "allowed_gpu_added_latency_samples": 384},
               "renderer": {"sha256": bound_host_identity[3]},
               "inputs": {"model_sha256": EXPECTED_A1_SHA256,
                          "audio_sha256": EXPECTED_INPUT_SHA256},
               "cells": []}
    for instances in (1, 4):
        for block in (32, 64, 128):
            runs = [run_case(host, snapshot_model, snapshot_input, output,
                             instances, block, mode, trial, frames, bound_host_identity)
                    for trial, mode in enumerate(("cpu", "gpu", "gpu", "cpu"), 1)]
            cpu = runs[0]
            gpu = runs[1]
            peak, rms, peak_sample, outside, compared_frames = aligned_residual(
                Path(cpu["wav"]), Path(gpu["wav"]), 384, 0,
                expected_rate=48000, expected_frames=frames)
            cell = {
                "instances": instances, "block_frames": block, "runs": runs,
                "cpu_a_a": cpu["sha256"] == runs[3]["sha256"],
                "gpu_a_a": gpu["sha256"] == runs[2]["sha256"],
                "peak_residual_dbfs": 20 * math.log10(peak) if peak else None,
                "rms_residual_dbfs": 20 * math.log10(rms) if rms else None,
                "residual_samples_above_-95_dbfs": outside,
                "residual_compared_frames": compared_frames,
            }
            summary["cells"].append(cell)
            if not cell["cpu_a_a"]:
                raise SystemExit(f"CPU A/A mismatch at {instances} instances, {block} frames")
            if not cell["gpu_a_a"]:
                raise SystemExit(f"GPU A/A mismatch at {instances} instances, {block} frames")
            if outside or compared_frames != frames - 384:
                raise SystemExit(f"residual gate failed at {instances} instances, {block} frames")
            for run in runs:
                if run["callback_p95_us"] <= 0 or run["callback_max_us"] <= 0:
                    raise SystemExit(f"timing telemetry missing at {instances} instances, {block} frames")
                if (run["deadline_misses"] or run["callback_overruns"] or run["max_completion_lateness_ns"]
                        or run["callback_p95_us"] > block * 1_000_000 / 48000):
                    raise SystemExit(f"callback deadline gate failed at {instances} instances, {block} frames")
            if instances > 1:
                cpu_lane_hashes = [cpu["sha256"]]
                gpu_lane_hashes = [gpu["sha256"]]
                for lane in range(2, instances + 1):
                    cpu_lane = Path(f"{cpu['lane_prefix']}-{lane}.wav")
                    cpu_repeat_lane = Path(f"{runs[3]['lane_prefix']}-{lane}.wav")
                    gpu_lane = Path(f"{gpu['lane_prefix']}-{lane}.wav")
                    gpu_repeat_lane = Path(f"{runs[2]['lane_prefix']}-{lane}.wav")
                    for path in (cpu_lane, cpu_repeat_lane, gpu_lane, gpu_repeat_lane):
                        if not path.is_file():
                            raise SystemExit(f"missing lane output: {path}")
                    cpu_lane_hash = sha256(cpu_lane)
                    cpu_repeat_lane_hash = sha256(cpu_repeat_lane)
                    gpu_lane_hash = sha256(gpu_lane)
                    gpu_repeat_lane_hash = sha256(gpu_repeat_lane)
                    if cpu_lane_hash != cpu_repeat_lane_hash:
                        raise SystemExit(f"CPU lane A/A mismatch at lane {lane}, {block} frames")
                    if gpu_lane_hash != gpu_repeat_lane_hash:
                        raise SystemExit(f"GPU lane A/A mismatch at lane {lane}, {block} frames")
                    cpu_lane_hashes.append(cpu_lane_hash)
                    gpu_lane_hashes.append(gpu_lane_hash)
                    lane_peak, _, _, lane_outside, lane_frames = aligned_residual(
                        cpu_lane, gpu_lane, 384, 0, expected_rate=48000, expected_frames=frames)
                    if lane_outside or lane_frames != compared_frames:
                        raise SystemExit(f"lane residual gate failed at lane {lane}, {block} frames")
                    cell.setdefault("extra_lanes", []).append({
                        "lane": lane, "cpu_sha256": sha256(cpu_lane), "gpu_sha256": sha256(gpu_lane),
                        "peak_residual_dbfs": 20 * math.log10(lane_peak) if lane_peak else None,
                    })
                if len(set(cpu_lane_hashes)) != instances:
                    raise SystemExit(f"CPU lane identity gate failed at {instances} instances, {block} frames")
                if len(set(gpu_lane_hashes)) != instances:
                    raise SystemExit(f"GPU lane identity gate failed at {instances} instances, {block} frames")
            cell["workload_verdict"] = classify_workload(cell, frames)
    cells = {(cell["instances"], cell["block_frames"]) for cell in summary["cells"]}
    if len(summary["cells"]) != 6 or len(cells) != 6 or any(
            len(run["runs"]) != 4 or len({(item["mode"], item["trial"]) for item in run["runs"]}) != 4
            for run in summary["cells"]):
        raise SystemExit("matrix contains stale or duplicate cases")
    summary["decision_counts"] = {
        decision: sum(cell["workload_verdict"]["decision"] == decision for cell in summary["cells"])
        for decision in ("GPU useful", "GPU not useful", "inconclusive")
    }
    destination = output / "summary.json"
    destination.write_text(json.dumps(summary, indent=2, allow_nan=False) + "\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
