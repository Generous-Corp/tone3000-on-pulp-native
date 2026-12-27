#!/usr/bin/env python3
"""Run a guarded, interleaved TONE3000 versus upstream VST3 benchmark.

The existing tone3000-render-model executable is the only host used here. The
command is intentionally fail-closed. It will not write a result summary when
build provenance, QoS evidence, render shape, or audio validity is missing.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
import plistlib
import statistics
import struct
import subprocess
import time
import wave
from pathlib import Path


RATES = (48000,)
BLOCKS = (128, 64)
MODES = ("cpu", "gpu")
INSTANCE_COUNTS = (1, 8, 16, 32, 64)
DEFAULT_ROUNDS = 3


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def plugin_executable(bundle: Path) -> Path:
    info_path = bundle / "Contents" / "Info.plist"
    with info_path.open("rb") as stream:
        name = plistlib.load(stream).get("CFBundleExecutable")
    if not isinstance(name, str) or not name:
        raise ValueError(f"{bundle}: missing CFBundleExecutable")
    executable = bundle / "Contents" / "MacOS" / name
    if not executable.is_file():
        raise ValueError(f"{bundle}: executable is missing")
    return executable


def release_record(path: Path) -> dict:
    try:
        record = json.loads(path.read_text())
    except (OSError, json.JSONDecodeError) as error:
        raise ValueError(f"invalid build record {path}: {error}") from error
    if not isinstance(record, dict):
        raise ValueError(f"invalid build record {path}: expected object")
    build = record.get("build", record)
    if not isinstance(build, dict) or build.get("type", build.get("build_type")) != "Release":
        raise ValueError(f"{path}: build is not Release")
    if build.get("source_git_dirty", record.get("source_git_dirty", False)) is not False:
        raise ValueError(f"{path}: source is dirty")
    return record


def read_wav(path: Path) -> tuple[int, tuple[float, ...]]:
    raw = path.read_bytes()
    if len(raw) < 44 or raw[:4] != b"RIFF" or raw[8:16] != b"WAVEfmt ":
        raise ValueError(f"{path}: invalid WAV")
    size, encoding, channels, rate, byte_rate, alignment, bits = struct.unpack_from("<IHHIIHH", raw, 16)
    if (size, encoding, channels, byte_rate, alignment, bits) != (16, 3, 2, rate * 8, 8, 32):
        raise ValueError(f"{path}: expected stereo float32 WAV")
    if raw[36:40] != b"data" or struct.unpack_from("<I", raw, 4)[0] != len(raw) - 8:
        raise ValueError(f"{path}: malformed WAV data")
    samples = tuple(value for (value,) in struct.iter_unpack("<f", raw[44:]))
    if not samples or not all(math.isfinite(value) for value in samples):
        raise ValueError(f"{path}: non-finite or empty audio")
    if max(abs(value) for value in samples) <= 1e-8:
        raise ValueError(f"{path}: silent output")
    return rate, samples


def qos_ok(path: Path) -> dict:
    try:
        receipt = json.loads(path.read_text())
    except (OSError, json.JSONDecodeError) as error:
        raise ValueError(f"invalid QoS receipt {path}: {error}") from error
    threads = receipt.get("threads") if isinstance(receipt, dict) else None
    if not isinstance(threads, list) or not threads:
        raise ValueError("QoS receipt has no thread records")
    lowered = [row for row in threads if not isinstance(row, dict) or row.get("lowered") is not False]
    if lowered:
        raise ValueError("a benchmark thread ran at lowered or unknown QoS")
    return receipt


def input_info(path: Path) -> tuple[int, int]:
    with wave.open(str(path), "rb") as audio:
        if audio.getnchannels() != 2:
            raise ValueError("input must be stereo")
        rate, frames = audio.getframerate(), audio.getnframes()
    if rate != 48000 or frames == 0:
        raise ValueError("input must be nonempty 48 kHz audio")
    return rate, frames


def run_one(args, mode: str, block: int, instances: int, stem: Path, source: Path, bundle: Path, state: bool) -> dict:
    wav, timings, metrics, log = (stem.with_suffix(suffix) for suffix in (".wav", ".ns", ".json", ".log"))
    command = [str(args.host), str(source), str(args.input), str(wav), str(timings),
               "--vst3", str(bundle), "--block", str(block), "--settle-ms", "850",
               "--preroll", "64", "--instances", str(instances), "--metrics", str(metrics)]
    if state:
        command.extend(("--state", str(source)))
    if mode == "gpu":
        command.extend(("--gpu", "on", "--pace", "on"))
    environment = dict(**__import__("os").environ)
    if mode == "cpu":
        environment.pop("PULP_TRACE_PATH", None)
    else:
        trace = stem.with_suffix(".pftrace")
        environment["PULP_TRACE_PATH"] = str(trace)
    started = time.monotonic_ns()
    with log.open("wb") as output:
        subprocess.run(command, stdout=output, stderr=subprocess.STDOUT, check=True,
                       timeout=args.timeout, env=environment)
    elapsed = (time.monotonic_ns() - started) / 1e6
    rate, samples = read_wav(wav)
    if rate != 48000 or len(samples) != args.frames * 2:
        raise ValueError(f"{stem}: render shape changed")
    values = [int(line) / 1000 for line in timings.read_text().split()]
    if not values or any(value <= 0 for value in values):
        raise ValueError(f"{stem}: invalid callback timing")
    metrics_data = json.loads(metrics.read_text())
    return {"mode": mode, "block": block, "elapsed_ms": elapsed,
            "callback_median_us": statistics.median(values),
            "callback_p99_us": statistics.quantiles(values, n=100, method="inclusive")[98]
            if len(values) > 1 else values[0],
            "callback_worst_us": max(values),
            "budget_us": block / 48000 * 1e6,
            "process_cpu_ms": metrics_data.get("render_process_cpu_us", 0) / 1000,
            "rss_mib": metrics_data.get("postrender_rss_bytes", 0) / 2**20,
            "plugin_load_ms": metrics_data.get("plugin_load_us", 0) / 1000,
            "wav": str(wav), "log": str(log), "trace": str(stem.with_suffix(".pftrace")) if mode == "gpu" else None}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, required=True)
    parser.add_argument("--upstream", type=Path, required=True)
    parser.add_argument("--port", type=Path, required=True)
    parser.add_argument("--upstream-state", type=Path, required=True)
    parser.add_argument("--port-preset", type=Path, required=True)
    parser.add_argument("--input", type=Path, required=True)
    parser.add_argument("--upstream-build-info", type=Path, required=True)
    parser.add_argument("--port-build-info", type=Path, required=True)
    parser.add_argument("--qos-receipt", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--rounds", type=int, default=DEFAULT_ROUNDS)
    parser.add_argument("--smoke", action="store_true", help="label output as a smoke run")
    parser.add_argument("--timeout", type=int, default=180)
    args = parser.parse_args()
    if args.rounds < 1:
        parser.error("--rounds must be positive")
    if not args.host.is_file() or not args.input.is_file():
        parser.error("host and input must exist")
    upstream_executable = plugin_executable(args.upstream)
    port_executable = plugin_executable(args.port)
    input_rate, frames = input_info(args.input)
    args.frames = frames
    records = {"upstream": release_record(args.upstream_build_info), "port": release_record(args.port_build_info)}
    qos = qos_ok(args.qos_receipt)
    args.output.mkdir(parents=True, exist_ok=True)
    results = []
    audio_hashes = {"upstream": [], "port": []}
    for block in BLOCKS:
        for mode in MODES:
            counts = (1, 8) if args.smoke else INSTANCE_COUNTS
            for instances in counts:
                # Upstream is CPU-only in v0.0.14. GPU cells therefore compare
                # the port GPU path to the same upstream CPU host configuration.
                for round_index in range(args.rounds):
                    order = (("upstream", True), ("port", False),
                             ("port", False), ("upstream", True))
                    for trial, (build, use_state) in enumerate(order, 1):
                        bundle = args.port if build == "port" else args.upstream
                        source = args.port_preset if build == "port" else args.upstream_state
                        stem = args.output / (f"r{round_index + 1}-b{block}-i{instances}-"
                                              f"{mode}-{trial}-{build}")
                        result = run_one(args, mode if build == "port" else "cpu",
                                         block, instances, stem, source, bundle, use_state)
                        result.update(build=build, instances=instances,
                                      round=round_index + 1, trial=trial,
                                      release_record=records[build])
                        results.append(result)
                        audio_hashes[build].append(sha256(Path(result["wav"])))
    summary = {"schema": "tone3000.benchmark.v1", "status": "smoke-not-a-result" if args.smoke else "complete",
               "host": str(args.host), "input": {"path": str(args.input), "sha256": sha256(args.input),
               "rate": input_rate, "frames": frames}, "rounds": args.rounds, "blocks": list(BLOCKS),
               "modes": list(MODES), "instances": list(INSTANCE_COUNTS), "upstream_executable": str(upstream_executable),
               "port_executable": str(port_executable), "qos": qos, "results": results,
               "repeatability": {key: len(set(value)) == 1 for key, value in audio_hashes.items()},
               "limitations": ["Upstream v0.0.14 has no GPU trace marks and is run CPU-only.",
                               "Editor frame/open measurements require the native editor host and are not in this headless command."]}
    (args.output / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    with (args.output / "summary.tsv").open("w") as table:
        table.write("build\tmode\tinstances\tblock\tcallback_median_us\tcallback_p99_us\tcallback_worst_us\tbudget_share\tprocess_cpu_ms\trss_mib\tplugin_load_ms\n")
        for row in results:
            table.write("{build}\t{mode}\t{instances}\t{block}\t{callback_median_us:.3f}\t{callback_p99_us:.3f}\t{callback_worst_us:.3f}\t{share:.4f}\t{process_cpu_ms:.3f}\t{rss_mib:.3f}\t{plugin_load_ms:.3f}\n".format(share=row["callback_p99_us"] / row["budget_us"], **row))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
