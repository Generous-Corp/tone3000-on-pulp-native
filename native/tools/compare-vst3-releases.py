#!/usr/bin/env python3
"""Measure one matched factory rig in released upstream and port VST3 bundles."""

import argparse
import hashlib
import json
import math
import plistlib
import runpy
import statistics
import subprocess
import wave
from pathlib import Path


def executable(bundle):
    with (bundle / "Contents/Info.plist").open("rb") as plist:
        name = plistlib.load(plist)["CFBundleExecutable"]
    return bundle / "Contents/MacOS" / name


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def input_shape(path, parity):
    try:
        with wave.open(str(path), "rb") as wav:
            if wav.getnchannels() != 2:
                raise ValueError("the factory comparison requires stereo input")
            rate, frames = wav.getframerate(), wav.getnframes()
    except wave.Error:
        # Older Python wave readers do not support the renderer's float32 WAVs.
        rate, samples = parity["samples"](path)
        frames = len(samples) // 2
    if rate not in (44100, 48000, 96000) or not frames:
        raise ValueError("expected nonempty input at 44.1, 48 or 96 kHz")
    return rate, frames


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("host", "upstream", "port", "upstream_state", "port_preset", "input", "output"):
        parser.add_argument(name, type=Path)
    parser.add_argument("--rounds", type=int, default=2, help="Number of CPU ABBA rounds")
    args = parser.parse_args()
    if args.rounds < 1:
        parser.error("--rounds must be at least one")
    parity = runpy.run_path(str(Path(__file__).with_name("check-gpu-parity.py")))
    rate, frames = input_shape(args.input, parity)
    args.output.mkdir(parents=True)
    inputs = [args.host.resolve(), executable(args.upstream), executable(args.port),
              args.upstream_state, args.port_preset, args.input]
    summary = {"input_sha256": {str(path): sha256(path) for path in inputs},
               "settings": {"block_frames": 128, "settle_ms": 850, "preroll_blocks": 64,
                            "rounds": args.rounds, "sample_rate": rate, "input_frames": frames}}
    runs = {"upstream": [], "port": []}
    audio = {"upstream": [], "port": []}
    for round_index in range(args.rounds):
        for trial, mode in enumerate(("upstream", "port", "port", "upstream"), start=1):
            stem = args.output / f"{round_index + 1}-{trial}-{mode}"
            wav, timings, metrics = (stem.with_suffix(suffix) for suffix in (".wav", ".ns", ".json"))
            source = args.upstream_state if mode == "upstream" else args.port_preset
            bundle = args.upstream if mode == "upstream" else args.port
            state = ["--state", str(source)] if mode == "upstream" else []
            command = [args.host.resolve(), source, args.input, wav, timings, "--vst3", bundle,
                       "--block", "128", "--settle-ms", "850", "--preroll", "64",
                       "--metrics", metrics, *state]
            with stem.with_suffix(".log").open("wb") as log:
                subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=90)
            durations = [int(value) / 1000 for value in timings.read_text().split()]
            if len(durations) != (frames + 127) // 128 or any(d <= 0 for d in durations):
                raise ValueError(f"invalid callback timings for {wav.name}")
            data = json.loads(metrics.read_text())
            runs[mode].append({
                "callback_median_us": statistics.median(durations),
                "callback_p95_us": (statistics.quantiles(durations, n=100, method="inclusive")[94]
                                    if len(durations) > 1 else durations[0]),
                "render_cpu_ms": data["render_process_cpu_us"] / 1000,
                "resident_mib": data["postrender_rss_bytes"] / 2**20,
                "instantiation_ms": data["plugin_load_us"] / 1000,
            })
            audio[mode].append(wav)

    summary["median_by_build"] = {
        mode: {metric: statistics.median(run[metric] for run in values) for metric in values[0]}
        for mode, values in runs.items()
    }
    summary["repeatability"] = {mode: len({sha256(wav) for wav in paths}) == 1
                                for mode, paths in audio.items()}
    # CPU factory runs use no latency shift or startup exclusion. Bind both
    # outputs to the source so two identically truncated renders cannot pass.
    peak, _, peak_sample, outside, _ = max(
        parity["aligned_residual"](upstream, port, 0, 0, rate, frames)
        for upstream in audio["upstream"] for port in audio["port"]
    )
    summary["audio"] = {"peak_residual_dbfs": 20 * math.log10(peak) if peak else None,
                        "peak_frame": peak_sample // 2, "outside_tolerance_samples": outside}
    (args.output / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    return int(outside != 0 or not all(summary["repeatability"].values()))


if __name__ == "__main__":
    raise SystemExit(main())
