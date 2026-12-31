#!/usr/bin/env python3
"""Measure one matched factory rig in released upstream and port VST3 bundles."""

import argparse
import json
import math
import os
import plistlib
import runpy
import statistics
import subprocess
import wave
from pathlib import Path

from benchmark_checks import (RATE, bundle_sha256, check_output, check_threads, converter,
                              metric, parse_paced_log, parse_slots, plugin_executable, read_wav,
                              sha256)


ABBA = ("upstream", "port", "port", "upstream")
BLOCK_FRAMES = 128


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


def require_cpu_pair(state, preset, port_version):
    """Only the converter's matching CPU preset qualifies for a factory run."""
    reader = converter()
    raw = reader.read_preset_bytes(state)
    if raw[:4] != b"T3KB" or preset.suffix != ".tonepreset":
        raise ValueError("expected a factory component state and native preset")
    root, end = reader.read_node(raw, 4)
    if (end != len(raw) or root["type"] != "TONE3000State" or
            root["properties"] != {"schemaVersion": 1, "inputMode": "Stereo"} or
            [child["type"] for child in root["children"]] != ["PARAMETERS", "ChainSnapshot"]):
        raise ValueError("expected the converter's stereo component state")
    # Reverse the converter's VST3 envelope and regenerate the port preset.
    # This binds the exact rig and excludes saved GPU requests even on a CPU fallback.
    root["children"][0]["type"] = "Params"
    body = {"type": "T3KPreset", "properties": {"schemaVersion": 1}, "children": root["children"]}
    # Replay the historical downmix only for the v0.0.4 bundle.
    expected = reader.native_preset(body, legacy_branch_input=port_version == "0.0.4")
    if expected != reader.read_preset_bytes(preset):
        raise ValueError("port preset differs from the matching CPU conversion")


def load_json(path, description):
    try:
        value = json.loads(path.read_text())
    except (FileNotFoundError, json.JSONDecodeError, UnicodeDecodeError) as error:
        raise ValueError(f"{description} is missing or malformed") from error
    if not isinstance(value, dict):
        raise ValueError(f"{description} is missing or malformed")
    return value


def callback_timings(path, source_frames):
    expected = (source_frames + BLOCK_FRAMES - 1) // BLOCK_FRAMES
    try:
        values = [int(value) for value in path.read_text().split()]
    except (FileNotFoundError, ValueError, UnicodeDecodeError) as error:
        raise ValueError(f"callback timings are missing or malformed for {path.stem}") from error
    if len(values) != expected or any(value <= 0 for value in values):
        raise ValueError(f"invalid callback timings for {path.stem}")
    return values


def callback_overruns(timings, frame_count, sample_rate):
    frames = [min(BLOCK_FRAMES, frame_count - index * BLOCK_FRAMES)
              for index in range(len(timings))]
    return sum(duration * sample_rate > count * 1_000_000_000
               for duration, count in zip(timings, frames))


def require_instance_count(data, instances, stem):
    if type(data.get("plugin_instance_count")) is not int or data["plugin_instance_count"] != instances:
        raise ValueError(f"wrong VST3 instance count for {stem.name}: "
                         f"expected {instances}, got {data.get('plugin_instance_count')!r}")


def paced_metrics(stem, instances, data, source_audio, sample_rate, timings):
    check_threads(load_json(stem.with_suffix(".threads.json"),
                            f"thread report for {stem.name}"))
    try:
        log = stem.with_suffix(".log").read_text()
    except (FileNotFoundError, UnicodeDecodeError) as error:
        raise ValueError(f"paced log is missing or malformed for {stem.name}") from error
    receipt = parse_paced_log(log)
    if max(receipt["deadline_misses"], receipt["overruns"]) > len(timings):
        raise ValueError(f"more deadline events than callbacks for {stem.name}")
    expected_overruns = callback_overruns(timings, len(source_audio), sample_rate)
    if receipt["overruns"] != expected_overruns:
        raise ValueError(f"callback overrun count disagrees with timings for {stem.name}")
    difference = parse_slots(log, instances, receipt["latency"])
    if difference != 0:
        raise ValueError(f"VST3 instances disagree for {stem.name}")
    check_output(stem.with_suffix(".wav"), source_audio, receipt["latency"])
    return dict(receipt, slot_max_difference=difference,
                peak_rss_mib=metric(data, "process_peak_rss_bytes") / 2**20)


def render_row(stem, data, timings, instances, source_audio, sample_rate):
    require_instance_count(data, instances, stem)
    durations = [value / 1000 for value in timings]
    row = {
        "callback_median_us": statistics.median(durations),
        "callback_p95_us": (statistics.quantiles(durations, n=100, method="inclusive")[94]
                            if len(durations) > 1 else durations[0]),
        "render_cpu_ms": metric(data, "render_process_cpu_us") / 1000,
        "resident_mib": metric(data, "postrender_rss_bytes") / 2**20,
        "instantiation_ms": metric(data, "plugin_load_us") / 1000,
    }
    if source_audio is not None:
        row.update(paced_metrics(stem, instances, data, source_audio, sample_rate, timings))
    return row


def validated_runs(reference, settings, source_audio):
    source_frames = settings["input_frames"]
    sample_rate = settings["sample_rate"]
    runs = {"upstream": [], "port": []}
    for round_index in range(1, settings["rounds"] + 1):
        for trial, mode in enumerate(ABBA, start=1):
            stem = reference / f"{round_index}-{trial}-{mode}"
            timings = callback_timings(stem.with_suffix(".ns"), source_frames)
            data = load_json(stem.with_suffix(".json"), f"metrics for {stem.name}")
            row = render_row(stem, data, timings, 1, source_audio, sample_rate)
            runs[mode].append(row)
    return runs


def median_runs(runs):
    return {
        mode: {key: statistics.median(run[key] for run in values)
               for key in values[0] if key not in ("deadline_misses", "overruns")}
        for mode, values in runs.items()
    }


def deadline_totals(runs):
    return {mode: {key: sum(row[key] for row in values)
                   for key in ("deadline_misses", "overruns")}
            for mode, values in runs.items()}


def comparison_inputs(args):
    """Fingerprint the entire VST3, including its provider and resources."""
    inputs = [args.host.resolve(), args.upstream_state, args.port_preset, args.input]
    bundles = {}
    for mode, path in (("upstream", args.upstream), ("port", args.port)):
        inputs.append(plugin_executable(path))
        info = plistlib.loads((path / "Contents/Info.plist").read_bytes())
        version, build = info.get("CFBundleShortVersionString"), info.get("CFBundleVersion")
        if not all(isinstance(v, str) and v.strip() for v in (version, build)):
            raise ValueError(f"missing VST3 version or build for {mode}")
        bundles[mode] = {"path": str(path), "version": version, "build": build,
                         "sha256": bundle_sha256(path)}
    return {"bundles": bundles, "input_sha256": {str(path): sha256(path) for path in inputs}}


def rendered_hashes(audio):
    return {mode: [sha256(wav) for wav in paths] for mode, paths in audio.items()}


def reference_hashes(reference, summary, *, paced, source_audio):
    """Require the exact passing solo or offline reference, including every WAV."""
    label = "one-instance" if paced else "offline"
    ref = load_json(reference / "summary.json", f"{label} reference summary")
    if ref.get("audio_passed") is not True:
        raise ValueError(f"{label} reference did not pass audio and deadline gates" if paced
                         else "offline reference did not pass audio")
    both = {"upstream": True, "port": True}
    if paced and (ref.get("deadlines_passed") is not True or ref.get("matches_offline_reference") != both):
        raise ValueError("one-instance reference did not pass audio and deadline gates")
    if ref.get("bundles") != summary["bundles"]:
        raise ValueError(f"{label} reference used different bundle identity")
    expected = dict(summary["settings"], paced=paced, instances=1)
    if ref.get("input_sha256") != summary["input_sha256"] or ref.get("settings") != expected:
        raise ValueError(f"{label} reference used different settings or inputs")
    runs = validated_runs(reference, expected, source_audio if paced else None)
    if ref.get("runs_by_build") != runs or ref.get("median_by_build") != median_runs(runs):
        raise ValueError(f"{label} reference has inconsistent run measurements")
    if paced:
        totals = deadline_totals(runs)
        if ref.get("totals_by_build") != totals or ref.get("deadlines_passed") is not (not any(
                count for values in totals.values() for count in values.values())):
            raise ValueError(f"{label} reference has inconsistent deadline measurements")
    audio = {"upstream": [], "port": []}
    for index in range(1, expected["rounds"] + 1):
        for trial, mode in enumerate(ABBA, start=1):
            audio[mode].append(reference / f"{index}-{trial}-{mode}.wav")
    if set(reference.glob("*.wav")) != set(audio["upstream"] + audio["port"]):
        raise ValueError(f"{label} reference has incomplete or unexpected WAV outputs")
    hashes = rendered_hashes(audio)
    if hashes != ref.get("output_sha256") or any(len(set(values)) != 1 for values in hashes.values()):
        raise ValueError(f"{label} reference WAV outputs changed or did not repeat")
    return hashes


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("host", "upstream", "port", "upstream_state", "port_preset", "input", "output"):
        parser.add_argument(name, type=Path)
    parser.add_argument("--rounds", type=int, default=2, help="Number of CPU ABBA rounds")
    parser.add_argument("--paced-instances", type=int, choices=(1, 4),
                        help="Pace one or four VST3 slots on the same stereo 48 kHz float32 input")
    parser.add_argument("--single-reference", type=Path,
                        help="Matching paced one-instance output directory, required for four slots")
    parser.add_argument("--offline-reference", type=Path,
                        help="Matching offline output directory, required for paced runs")
    args = parser.parse_args()
    if bool(args.single_reference) != (args.paced_instances == 4):
        parser.error("--single-reference is required only with --paced-instances 4")
    if bool(args.offline_reference) != bool(args.paced_instances):
        parser.error("--offline-reference is required only with --paced-instances")
    if args.rounds < 1:
        parser.error("--rounds must be at least one")
    parity = runpy.run_path(str(Path(__file__).with_name("check-gpu-parity.py")))
    rate, frames = input_shape(args.input, parity)
    inputs = comparison_inputs(args)
    require_cpu_pair(args.upstream_state, args.port_preset, inputs["bundles"]["port"]["version"])
    source_audio = None
    if args.paced_instances:
        if rate != RATE:
            parser.error("paced comparisons require 48 kHz input")
        _, source_audio = read_wav(args.input)
    args.output.mkdir(parents=True)
    home = args.output / "home"
    home.mkdir()
    environment = dict(os.environ, CFFIXED_USER_HOME=str(home.resolve()))
    environment.pop("PULP_TRACE_PATH", None)
    summary = {**inputs,
               "settings": {"block_frames": 128, "settle_ms": 850, "preroll_blocks": 64,
                            "paced": bool(args.paced_instances), "instances": args.paced_instances or 1,
                            "rounds": args.rounds, "sample_rate": rate, "input_frames": frames}}
    references = {}
    for label, path, paced in (("offline_reference", args.offline_reference, False),
                               ("single_instance", args.single_reference, True)):
        if path:
            references[label] = reference_hashes(path, summary, paced=paced, source_audio=source_audio)
    runs = {"upstream": [], "port": []}
    audio = {"upstream": [], "port": []}
    for round_index in range(args.rounds):
        for trial, mode in enumerate(ABBA, start=1):
            stem = args.output / f"{round_index + 1}-{trial}-{mode}"
            wav, timings, metrics = (stem.with_suffix(suffix) for suffix in (".wav", ".ns", ".json"))
            source = args.upstream_state if mode == "upstream" else args.port_preset
            bundle = args.upstream if mode == "upstream" else args.port
            state = ["--state", str(source)] if mode == "upstream" else []
            command = [args.host.resolve(), source, args.input, wav, timings, "--vst3", bundle,
                       "--block", "128", "--settle-ms", "850", "--preroll", "64",
                       "--metrics", metrics, *state]
            log_path = stem.with_suffix(".log")
            if args.paced_instances:
                threads = stem.with_suffix(".threads.json")
                command.extend(["--pace", "on", "--instances", str(args.paced_instances),
                                "--thread-report", threads])
            with log_path.open("wb") as log:
                subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=True,
                               timeout=90, env=environment)
            timing_values = callback_timings(timings, frames)
            data = load_json(metrics, f"metrics for {stem.name}")
            instances = args.paced_instances or 1
            row = render_row(stem, data, timing_values, instances, source_audio, rate)
            if args.paced_instances:
                # Pitch processing can add latency on CPU. Both builds must
                # agree without a latency shift or skipping any audio.
                if runs["upstream"] and row["latency"] != runs["upstream"][0]["latency"]:
                    raise ValueError(f"VST3 latency changed for {wav.name}")
            runs[mode].append(row)
            audio[mode].append(wav)

    if comparison_inputs(args) != inputs:
        raise ValueError("benchmark inputs or VST3 bundles changed during rendering")
    summary["runs_by_build"] = runs
    summary["median_by_build"] = median_runs(runs)
    missed = False
    if args.paced_instances:
        summary["totals_by_build"] = deadline_totals(runs)
        missed = any(count for totals in summary["totals_by_build"].values() for count in totals.values())
    outputs = summary["output_sha256"] = rendered_hashes(audio)
    summary["repeatability"] = {mode: len(set(hashes)) == 1 for mode, hashes in outputs.items()}
    # CPU factory runs use no latency shift or startup exclusion. Bind both
    # outputs to the source so two identically truncated renders cannot pass.
    peak, _, peak_sample, outside, _ = max(
        parity["aligned_residual"](upstream, port, 0, 0, rate, frames)
        for upstream in audio["upstream"] for port in audio["port"]
    )
    summary["audio"] = {"peak_residual_dbfs": 20 * math.log10(peak) if peak else None,
                        "peak_frame": peak_sample // 2, "outside_tolerance_samples": outside}
    summary["audio_passed"] = outside == 0 and all(summary["repeatability"].values())
    for label, hashes in references.items():
        matches = {mode: values == hashes[mode] for mode, values in outputs.items()}
        summary["matches_" + label] = matches
        summary["audio_passed"] &= all(matches.values())
    if args.paced_instances:
        summary["deadlines_passed"] = not missed
    (args.output / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    return int(not summary["audio_passed"] or missed)


if __name__ == "__main__":
    raise SystemExit(main())
