#!/usr/bin/env python3
"""Reproducible CPU/A1-GPU host matrix for the native TONE3000 renderer.

Each cell runs CPU, GPU, GPU, CPU in fresh processes. The two same-mode runs
are the A/A control. The middle pair supplies the CPU/GPU residual comparison.
The renderer's paced log and nanosecond timing file provide deadline and p95
callback measurements without adding timing work to the audio process.
"""

import argparse
import hashlib
import json
import math
import re
import runpy
import subprocess
import wave
from pathlib import Path

PARITY = runpy.run_path(str(Path(__file__).with_name("check-gpu-parity.py")))
aligned_residual = PARITY["aligned_residual"]
samples = PARITY["samples"]
EXPECTED_A1_SHA256 = "ceb53469a19ce278e2235da982ae676cb8d5451a8de22a7ecc7a2617d07224d1"


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def percentile(values, fraction):
    ordered = sorted(values)
    if len(ordered) == 1:
        return ordered[0]
    position = (len(ordered) - 1) * fraction
    lower = math.floor(position)
    upper = math.ceil(position)
    return ordered[lower] + (ordered[upper] - ordered[lower]) * (position - lower)


def log_value(log, pattern, default=None):
    match = re.search(pattern, log, re.MULTILINE)
    return int(match.group(1)) if match else default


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


def run_case(host, model, input_path, directory, instances, block, mode, trial):
    stem = directory / f"{instances}inst-{block}frames-{mode}-{trial}"
    for path in (stem.with_suffix(".wav"), stem.with_suffix(".ns"), stem.with_suffix(".log")):
        path.unlink(missing_ok=True)
    for lane in range(2, instances + 1):
        (Path(f"{stem}-lane-{lane}.wav")).unlink(missing_ok=True)
    command = [str(host), str(model), str(input_path), str(stem.with_suffix(".wav")),
               str(stem.with_suffix(".ns")), "--block", str(block), "--pace", "on",
               "--instances", str(instances)]
    if instances > 1:
        command += ["--lane-output-prefix", str(stem) + "-lane"]
    if mode == "gpu":
        command += ["--gpu", "on"]
    with stem.with_suffix(".log").open("w") as log:
        subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=300)
    timing_path = stem.with_suffix(".ns")
    if not timing_path.is_file():
        raise SystemExit(f"renderer did not produce timing telemetry: {timing_path}")
    timings = [int(value) / 1000 for value in timing_path.read_text().split()]
    if len(timings) < 2 or not all(math.isfinite(value) and value >= 0 for value in timings):
        raise SystemExit(f"renderer produced empty timing telemetry: {timing_path}")
    log_text = stem.with_suffix(".log").read_text()
    aggregate = re.search(
        r"^instances=(\d+) gpu_instances=(\d+) total_gpu_blocks=(\d+) "
        r"total_fallback_blocks=(\d+) callback_overruns=(\d+)$",
        log_text,
        re.MULTILINE,
    )
    instance_gpu = [tuple(map(int, row)) for row in re.findall(
        r"^instance_gpu index=(\d+) stages=(\d+) blocks=(\d+) fallback=(\d+)$",
        log_text,
        re.MULTILINE,
    )]
    return {
        "mode": mode,
        "trial": trial,
        "wav": str(stem.with_suffix(".wav")),
        "sha256": sha256(stem.with_suffix(".wav")),
        "callback_p95_us": percentile(timings, .95),
        "callback_max_us": max(timings),
        "deadline_misses": log_value(log_text, r"scheduled_deadline_misses=(\d+)"),
        "callback_overruns": log_value(log_text, r"callback_overruns=(\d+)"),
        "aggregate_instances": int(aggregate.group(1)) if aggregate else None,
        "aggregate_gpu_instances": int(aggregate.group(2)) if aggregate else None,
        "aggregate_gpu_blocks": int(aggregate.group(3)) if aggregate else None,
        "aggregate_fallback_blocks": int(aggregate.group(4)) if aggregate else None,
        "instance_gpu": instance_gpu,
        "gpu_blocks": log_value(log_text, r"gpu_blocks=(\d+)"),
        "fallback_blocks": log_value(log_text, r"fallback_blocks=(\d+)"),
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
    validate_a1_model(args.model)
    validate_stereo_48k_input(args.input)
    summary = {"settings": {"instances": [1, 4], "blocks": [32, 64, 128],
                             "alternation": ["cpu", "gpu", "gpu", "cpu"]},
               "inputs": {str(path): sha256(path) for path in (args.host, args.model, args.input)},
               "cells": []}
    for instances in (1, 4):
        for block in (32, 64, 128):
            runs = [run_case(args.host, args.model, args.input, args.output,
                             instances, block, mode, trial)
                    for trial, mode in enumerate(("cpu", "gpu", "gpu", "cpu"), 1)]
            cpu = runs[0]
            gpu = runs[1]
            peak, rms, peak_sample, outside, compared_frames = aligned_residual(
                Path(cpu["wav"]), Path(gpu["wav"]), 384, 0, samples(Path(cpu["wav"]))[0])
            summary["cells"].append({
                "instances": instances, "block_frames": block, "runs": runs,
                "cpu_a_a": cpu["sha256"] == runs[3]["sha256"],
                "gpu_a_a": gpu["sha256"] == runs[2]["sha256"],
                "peak_residual_dbfs": 20 * math.log10(peak) if peak else -math.inf,
                "rms_residual_dbfs": 20 * math.log10(rms) if rms else None,
                "residual_samples_above_-95_dbfs": outside,
                "residual_compared_frames": compared_frames,
            })
            if not summary["cells"][-1]["cpu_a_a"]:
                raise SystemExit(f"CPU A/A mismatch at {instances} instances, {block} frames")
            if not summary["cells"][-1]["gpu_a_a"]:
                raise SystemExit(f"GPU A/A mismatch at {instances} instances, {block} frames")
            if summary["cells"][-1]["peak_residual_dbfs"] > -95.0:
                raise SystemExit(f"residual gate failed at {instances} instances, {block} frames")
            for run in runs:
                if run["deadline_misses"] is None:
                    raise SystemExit(f"deadline telemetry missing at {instances} instances, {block} frames")
                if instances > 1 and run["callback_overruns"] is None:
                    raise SystemExit(f"aggregate overrun telemetry missing at {instances} instances, {block} frames")
                if run["mode"] == "gpu" and any(run[key] is None for key in ("gpu_blocks", "fallback_blocks")):
                    raise SystemExit(f"GPU telemetry missing at {instances} instances, {block} frames")
                if run["mode"] == "gpu" and instances > 1:
                    if (run["aggregate_instances"] != instances or
                            run["aggregate_gpu_instances"] != instances or
                            run["aggregate_gpu_blocks"] <= 0 or
                            run["aggregate_fallback_blocks"] != 0):
                        raise SystemExit(f"aggregate GPU telemetry failed at {instances} instances, {block} frames")
                    if (len(run["instance_gpu"]) != instances or
                            [index for index, _, _, _ in run["instance_gpu"]] != list(range(instances)) or
                            any(stages == 0 or blocks == 0 or fallback != 0
                                for _, stages, blocks, fallback in run["instance_gpu"])):
                        raise SystemExit(f"per-instance GPU telemetry failed at {instances} instances, {block} frames")
                if run["callback_p95_us"] <= 0 or run["callback_max_us"] <= 0:
                    raise SystemExit(f"timing telemetry missing at {instances} instances, {block} frames")
                if run["deadline_misses"] or (run["callback_overruns"] or 0):
                    raise SystemExit(f"callback deadline gate failed at {instances} instances, {block} frames")
            if gpu["gpu_blocks"] <= 0 or gpu["fallback_blocks"]:
                raise SystemExit(f"GPU delivery gate failed at {instances} instances, {block} frames")
            if instances > 1:
                for lane in range(2, instances + 1):
                    cpu_lane = Path(f"{cpu['lane_prefix']}-{lane}.wav")
                    cpu_repeat_lane = Path(f"{runs[3]['lane_prefix']}-{lane}.wav")
                    gpu_lane = Path(f"{gpu['lane_prefix']}-{lane}.wav")
                    gpu_repeat_lane = Path(f"{runs[2]['lane_prefix']}-{lane}.wav")
                    for path in (cpu_lane, cpu_repeat_lane, gpu_lane, gpu_repeat_lane):
                        if not path.is_file():
                            raise SystemExit(f"missing lane output: {path}")
                    if sha256(cpu_lane) != sha256(cpu_repeat_lane):
                        raise SystemExit(f"CPU lane A/A mismatch at lane {lane}, {block} frames")
                    if sha256(gpu_lane) != sha256(gpu_repeat_lane):
                        raise SystemExit(f"GPU lane A/A mismatch at lane {lane}, {block} frames")
                    lane_peak, _, _, _, _ = aligned_residual(
                        cpu_lane, gpu_lane, 384, 0, samples(cpu_lane)[0]
                    )
                    lane_db = 20 * math.log10(lane_peak) if lane_peak else -math.inf
                    if lane_db > -95.0:
                        raise SystemExit(f"lane residual gate failed at lane {lane}, {block} frames")
    destination = args.output / "summary.json"
    destination.write_text(json.dumps(summary, indent=2) + "\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
