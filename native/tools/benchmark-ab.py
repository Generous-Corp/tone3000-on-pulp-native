#!/usr/bin/env python3
"""Compare this port's VST3 with the original plug-in's VST3 in one headless host.

Three subcommands:

  build     build one plug-in in a new directory and write the record `run` requires
  a1-state  write the original's component state for the A1 rig
  run       timed cells, paced and untraced
  trace   one separate traced render of this port, queried with benchmark-ab.sql

`run` has two groups of cells. `match` renders the factory rig on both plug-ins
on the CPU. `gpu` renders an A1 rig on the original (CPU) and on this port (CPU
and GPU). A refusal stops the run before any summary is written; finished cells
remain in cells.jsonl.
"""
from __future__ import annotations

import argparse
import json
import os
import statistics
import subprocess
import sys
from pathlib import Path

from benchmark_checks import (
    GPU_ADDED_LATENCY, MATCH_LIMIT_DBFS, RATE, Refused, a1_cabinet_settings, a1_state,
    build_record, check_output, check_threads, compare, dbfs, is_traced, metric, parse_delivery,
    parse_paced_log, parse_slots, plugin_executable, read_wav, release_record, residual, sha256,
    write_wav,
)


BLOCKS = (128, 64)
SMOKE_INSTANCES = (1,)
INSTANCE_COUNTS = (1, 8, 16, 32, 64)
DEFAULT_ROUNDS = 3
# The original mutes its output until its models have loaded, which for the A1
# rig takes more than a second.
SETTLE_MS = 3000
# A rig with per-block settings on the GPU needs more than 64 silent callbacks
# before its output settles to the CPU render.
PREROLL_BLOCKS = 1024
# Silence appended to the input, so a delayed render still carries the input's end.
TAIL_FRAMES = 4800
SQL_PATH = Path(__file__).with_name("benchmark-ab.sql")


# Rendering

def build_command(host: Path, source: Path, input_path: Path, stem: Path, *, block: int,
                  instances: int, bundle: Path | None = None, state: bool = False,
                  cabinet: Path | None = None, cabinet_settings: str | None = None,
                  gpu: bool = False) -> list[str]:
    """One paced render. Without a bundle it is the headless delivery probe."""
    if source.suffix == ".tonepreset" and (gpu or cabinet):
        raise Refused("a preset supplies its own rig and GPU preference")
    command = [str(host), str(source), str(input_path), f"{stem}.wav", f"{stem}.ns",
               "--block", str(block), "--pace", "on", "--instances", str(instances)]
    if bundle is None:
        command += ["--shadow-report", "on"]
    else:
        command += ["--vst3", str(bundle), "--settle-ms", str(SETTLE_MS),
                    "--preroll", str(PREROLL_BLOCKS), "--metrics", f"{stem}.json",
                    "--thread-report", f"{stem}.threads.json"]
    if state:
        command += ["--state", str(source)]
    elif source.suffix != ".tonepreset":
        command += ["--gate", "off"]
    if cabinet:
        command += ["--cabinet", str(cabinet)]
    if cabinet_settings:
        command += ["--block-settings", cabinet_settings]
    if gpu:
        command += ["--gpu", "on"]
    return command


def child_environment(home: Path, trace: Path | None = None) -> dict:
    environment = dict(os.environ)
    # Both plug-ins read and write per-user settings. Give them an empty home.
    environment["CFFIXED_USER_HOME"] = str(home.resolve())
    for name in ("PULP_TRACE_PATH", "PULP_TRACE_SECONDS", "PULP_TRACE_RING_KB"):
        environment.pop(name, None)
    if trace:
        environment["PULP_TRACE_PATH"] = str(trace.resolve())
    return environment


def execute(command: list[str], stem: Path, environment: dict, timeout: int) -> str:
    log = Path(f"{stem}.log")
    with log.open("wb") as output:
        try:
            subprocess.run(command, stdout=output, stderr=subprocess.STDOUT, check=True,
                           env=environment, timeout=timeout)
        except (subprocess.CalledProcessError, subprocess.TimeoutExpired) as error:
            raise Refused(f"{stem}: renderer failed; see {log}") from error
    return log.read_text()


def render(args, stem: Path, command: list[str], input_frames, block: int, instances: int) -> tuple[dict, list]:
    log = execute(command, stem, child_environment(args.output / "home"), args.timeout)
    receipt = parse_paced_log(log)
    frames = check_output(Path(f"{stem}.wav"), input_frames, receipt["latency"])
    values = [int(line) / 1000 for line in Path(f"{stem}.ns").read_text().split()]
    if len(values) != (len(input_frames) + block - 1) // block or min(values) <= 0:
        raise Refused(f"{stem}: callback timings are incomplete")
    try:
        metrics = json.loads(Path(f"{stem}.json").read_text())
        threads = json.loads(Path(f"{stem}.threads.json").read_text())
    except (OSError, json.JSONDecodeError) as error:
        raise Refused(f"{stem}: missing renderer report: {error}") from error
    if metrics.get("plugin_instance_count") != instances:
        raise Refused(f"{stem}: wrong instance count")
    budget = block / RATE * 1e6
    p99 = statistics.quantiles(values, n=100, method="inclusive")[98]
    difference = parse_slots(log, instances, receipt["latency"])
    return {"slot_max_difference": difference,
            "slots_match": dbfs(difference) <= MATCH_LIMIT_DBFS,
            "latency": receipt["latency"], "deadline_misses": receipt["deadline_misses"],
            "overruns": receipt["overruns"], "callback_median_us": statistics.median(values),
            "callback_p99_us": p99, "callback_worst_us": max(values), "budget_us": budget,
            "p99_budget_share": p99 / budget,
            "process_cpu_ms": metric(metrics, "render_process_cpu_us") / 1000,
            "rss_mib": metric(metrics, "postrender_rss_bytes") / 2**20,
            "plugin_load_ms": metric(metrics, "plugin_load_us") / 1000,
            "sustained": receipt["overruns"] == 0 and receipt["deadline_misses"] == 0,
            "threads": check_threads(threads), "wav_sha256": sha256(Path(f"{stem}.wav"))}, frames


def run(args) -> int:
    for path in (args.host, args.input, args.upstream_state, args.upstream_a1_state, args.port_preset,
                 args.model, args.cabinet):
        if not path.is_file():
            raise Refused(f"missing input file {path}")
    records = {"upstream": release_record(args.upstream_build_info, args.upstream),
               "port": release_record(args.port_build_info, args.port)}
    if is_traced(args.upstream) or is_traced(args.port):
        raise Refused("a bundle has tracing compiled in; time the shipping build")
    cabinet_settings = a1_cabinet_settings(args.upstream_a1_state.read_bytes(), args.model, args.cabinet)
    rate, source_frames = read_wav(args.input)
    if rate != RATE:
        raise Refused("the input must be 48 kHz")
    args.output.mkdir(parents=True)
    (args.output / "home").mkdir()
    input_frames = source_frames + [(0.0, 0.0)] * TAIL_FRAMES
    padded = args.output / "input-padded.wav"
    write_wav(padded, input_frames)
    counts = args.instances or (SMOKE_INSTANCES if args.smoke else INSTANCE_COUNTS)
    status = "smoke-not-a-result" if args.smoke else "complete"
    groups = {"match": ("upstream", "port"), "gpu": ("upstream-a1", "port-cpu", "port-gpu")}
    cells, probes, matches, controls = [], [], [], []
    for block in args.blocks:
        for instances in counts:
            reference = {}
            for group, names in groups.items():
                order = names + names[::-1]  # ABBA, or ABCCBA
                renders = {name: [] for name in names}
                for round_index in range(args.rounds):
                    for trial, name in enumerate(order, 1):
                        stem = args.output / f"b{block}-i{instances}-{group}-r{round_index + 1}-{trial}-{name}"
                        options = dict(block=block, instances=instances)
                        if name.startswith("upstream"):
                            source = args.upstream_state if name == "upstream" else args.upstream_a1_state
                            options.update(bundle=args.upstream, state=True)
                        elif name == "port":
                            source = args.port_preset
                            options.update(bundle=args.port)
                        else:
                            source = args.model
                            options.update(bundle=args.port, cabinet=args.cabinet,
                                           cabinet_settings=cabinet_settings, gpu=name == "port-gpu")
                        command = build_command(args.host, source, padded, stem, **options)
                        row, frames = render(args, stem, command, input_frames, block, instances)
                        row.update(status=status, group=group, build=name, block=block,
                                   instances=instances, round=round_index + 1, trial=trial)
                        cells.append(row)
                        with (args.output / "cells.jsonl").open("a") as finished:
                            finished.write(json.dumps(row) + "\n")
                        if name != "port-gpu" and row["latency"] != 0:
                            raise Refused(f"{stem}: {name} added latency, so it did not run on "
                                          "the CPU alone")
                        if not row["slots_match"] and not (name == "port-gpu" and not row["sustained"]):
                            raise Refused(f"{stem}: an instance's audio differs from the first's")
                        renders[name].append((frames, row))
                label = f"block {block}, {instances} instances"
                if group == "match":
                    pairs = [("upstream", "port")]
                else:
                    pairs = [("upstream-a1", "port-cpu"), ("port-cpu", "port-gpu")]
                for first, second in pairs:
                    for base in renders[first]:
                        for other in renders[second]:
                            if second == "port-gpu" and \
                                    other[1]["latency"] != base[1]["latency"] + GPU_ADDED_LATENCY:
                                raise Refused(
                                    "the port VST3 did not add the GPU latency, so it ran on the CPU")
                            measured = compare(base, other, f"{label}, {first} vs {second}",
                                               len(source_frames))
                            matches.append(dict(measured, block=block, instances=instances))
                reference[group] = renders[names[0] if group == "match" else "port-cpu"][0]
            # The matcher must tell two different rigs apart.
            (factory, factory_row), (a1, a1_row) = reference["match"], reference["gpu"]
            control = residual(factory, factory_row["latency"], a1, a1_row["latency"],
                               len(source_frames))
            if control["peak_dbfs"] <= MATCH_LIMIT_DBFS:
                raise Refused("the two different rigs match, so the audio check proves nothing")
            controls.append(dict(control, block=block, instances=instances))
            stem = args.output / f"b{block}-i{instances}-gpu-delivery-probe"
            command = build_command(args.host, args.model, padded, stem, block=block,
                                    instances=instances, cabinet=args.cabinet,
                                    cabinet_settings=cabinet_settings, gpu=True)
            log = execute(command, stem, child_environment(args.output / "home"), args.timeout)
            probes.append(dict(parse_delivery(log, instances,
                                              (len(input_frames) + block - 1) // block),
                               block=block, instances=instances))
    repeatability = {}
    for row in cells:
        key = f"{row['group']}/{row['build']}/b{row['block']}/i{row['instances']}"
        repeatability.setdefault(key, set()).add(row["wav_sha256"])
    summary = {
        "schema": "tone3000.benchmark.v3", "status": status,
        "rounds": args.rounds, "blocks": list(args.blocks), "instances": list(counts),
        "settle_ms": SETTLE_MS, "preroll_blocks": PREROLL_BLOCKS,
        "sha256": {"host": sha256(args.host), "input": sha256(args.input),
                   "upstream_state": sha256(args.upstream_state),
                   "upstream_a1_state": sha256(args.upstream_a1_state),
                   "port_preset": sha256(args.port_preset),
                   "model": sha256(args.model), "cabinet": sha256(args.cabinet),
                   "upstream_executable": sha256(plugin_executable(args.upstream)),
                   "port_executable": sha256(plugin_executable(args.port))},
        "builds": records, "cells": cells, "audio_matches": matches,
        "different_rig_control": controls, "gpu_delivery_probes": probes,
        "one_output_per_cell": {key: len(value) == 1 for key, value in repeatability.items()},
        "not_sustained": sorted({f"{row['group']}/{row['build']}/b{row['block']}/i{row['instances']}"
                                 for row in cells if not row["sustained"]}),
        "limitations": [
            "The original has no GPU path: its A1 cells run on the CPU.",
            "GPU block counts come from a headless render of the same processor code, "
            "not from the VST3 bundle, which exposes none.",
            "Callbacks run on an ordinary-priority thread, not a DAW real-time thread; "
            "the original's own worker threads are real-time.",
            "The original's multi-core option is at its default, on.",
            "Read callback time together with process_cpu_ms: the original's workers, and the "
            "port's GPU path and CPU shadow, also run off the callback thread.",
            "With more than one instance, a callback time covers all instances in turn.",
            "Each VST3 instance's audio and latency are checked against the first. Its GPU block "
            "counts are not observable.",
            "One overrun or deadline miss marks a cell not sustained, and other load on the "
            "host can cause it.",
        ],
    }
    (args.output / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    columns = ("status", "group", "build", "block", "instances", "round", "trial", "latency",
               "sustained", "callback_median_us", "callback_p99_us", "callback_worst_us",
               "p99_budget_share", "overruns", "deadline_misses", "process_cpu_ms", "rss_mib",
               "plugin_load_ms")
    with (args.output / "summary.tsv").open("w") as table:
        table.write("\t".join(columns) + "\n")
        for row in cells:
            table.write("\t".join(
                f"{row[c]:.3f}" if isinstance(row[c], float) else str(row[c]) for c in columns) + "\n")
    print(f"{status}: {len(cells)} timed renders, summary in {args.output}")
    return 0


# Trace

def sql_queries(text: str) -> list[str]:
    stripped = "\n".join(line for line in text.splitlines() if not line.lstrip().startswith("--"))
    return [query.strip() for query in stripped.split(";") if query.strip()]


def require_rows(query: str, output: str) -> int:
    """trace_processor prints a header line and then one line per row."""
    rows = [line for line in output.splitlines() if line.strip()]
    if len(rows) < 2:
        raise Refused(f"trace query returned no rows: {' '.join(query.split())[:120]}")
    return len(rows) - 1


def trace(args) -> int:
    record = release_record(args.port_build_info, args.port)
    if not is_traced(args.port):
        raise Refused("the port bundle has no tracing; build it with PULP_TRACING=ON")
    queries = sql_queries(SQL_PATH.read_text())
    if not queries:
        raise Refused(f"{SQL_PATH.name} holds no query, so the trace would not be checked")
    args.output.mkdir(parents=True)
    (args.output / "home").mkdir()
    rate, input_frames = read_wav(args.input)
    stem = args.output / "trace"
    capture = args.output / "port.pftrace"
    command = build_command(args.host, args.model, args.input, stem, block=args.block, instances=1,
                            bundle=args.port, cabinet=args.cabinet, gpu=True)
    log = execute(command, stem, child_environment(args.output / "home", capture), args.timeout)
    check_output(Path(f"{stem}.wav"), input_frames, parse_paced_log(log)["latency"])
    if not capture.is_file() or not capture.stat().st_size:
        raise Refused("the port bundle wrote no trace")
    rows = []
    for index, query in enumerate(queries, 1):
        result = subprocess.run([str(args.trace_processor), "-Q", query, str(capture)],
                                check=True, capture_output=True, text=True, timeout=args.timeout)
        (args.output / f"query-{index}.txt").write_text(result.stdout)
        rows.append(require_rows(query, result.stdout))
    (args.output / "trace-summary.json").write_text(json.dumps(
        {"status": "diagnostic-trace-not-a-timing", "build": record,
         "trace_sha256": sha256(capture), "rows_per_query": rows}, indent=2) + "\n")
    print(f"trace: {len(rows)} queries returned {rows} rows")
    return 0


def integers(text: str) -> tuple[int, ...]:
    values = tuple(int(value) for value in text.split(","))
    if not values or min(values) < 1:
        raise argparse.ArgumentTypeError("expected positive integers")
    if len(set(values)) != len(values):
        raise argparse.ArgumentTypeError("expected unique integers")
    return values


def parser() -> argparse.ArgumentParser:
    main_parser = argparse.ArgumentParser(description=__doc__,
                                          formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = main_parser.add_subparsers(dest="command", required=True)
    build = commands.add_parser("build")
    build.add_argument("--source", type=Path, required=True, help="CMake source directory")
    build.add_argument("--build-dir", type=Path, required=True, help="must not exist")
    build.add_argument("--bundle", required=True, help="bundle path inside the build directory")
    build.add_argument("--target", action="append", required=True)
    build.add_argument("--configure", action="append", default=[], metavar="-DNAME=VALUE")
    build.add_argument("--output", type=Path, required=True)
    state = commands.add_parser("a1-state")
    for name in ("upstream-state", "model", "output"):
        state.add_argument(f"--{name}", type=Path, required=True)
    timed = commands.add_parser("run")
    traced = commands.add_parser("trace")
    for command in (timed, traced):
        for name in ("host", "port", "port-build-info", "input", "model", "cabinet", "output"):
            command.add_argument(f"--{name}", type=Path, required=True)
        command.add_argument("--timeout", type=int, default=600)
    for name in ("upstream", "upstream-build-info", "upstream-state", "upstream-a1-state", "port-preset"):
        timed.add_argument(f"--{name}", type=Path, required=True)
    timed.add_argument("--rounds", type=int, default=DEFAULT_ROUNDS)
    timed.add_argument("--blocks", type=integers, default=BLOCKS)
    timed.add_argument("--instances", type=integers)
    timed.add_argument("--smoke", action="store_true", help="label the output as a smoke run")
    traced.add_argument("--trace-processor", type=Path, required=True)
    traced.add_argument("--block", type=int, default=128)
    return main_parser


def main(argv=None) -> int:
    args = parser().parse_args(argv)
    try:
        if args.command == "build":
            record = build_record(args.source, args.build_dir, args.bundle, args.target,
                                  args.configure)
            args.output.write_text(json.dumps(record, indent=2) + "\n")
            return 0
        if args.command == "a1-state":
            args.output.write_bytes(a1_state(args.upstream_state.read_bytes(), args.model.read_bytes()))
            return 0
        if args.command == "run":
            if args.rounds < 1:
                raise Refused("--rounds must be positive")
            return run(args)
        return trace(args)
    except Refused as error:
        print(f"refused: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
