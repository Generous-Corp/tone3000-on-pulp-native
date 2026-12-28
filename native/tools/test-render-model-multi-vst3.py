#!/usr/bin/env python3
"""Exercise four VST3 slots without loading any headless model processors."""
from __future__ import annotations

import argparse
import json
import os
import struct
import subprocess
import sys
import tempfile
import wave
from pathlib import Path


def check_slots(renderer: Path, vst3: Path) -> None:
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        audio = root / "input.wav"
        with wave.open(str(audio), "wb") as wav:
            wav.setparams((2, 2, 48000, 0, "NONE", ""))
            wav.writeframes(b"".join(struct.pack("<hh", (i % 127 - 63) * 32, (i % 97 - 48) * 16)
                                     for i in range(4097)))
        # A default-state VST3 never needs a model. Any accidental headless
        # lane will try to open this deliberately absent file and fail.
        cmd = [renderer, root / "absent.nam", audio, root / "lane-1.wav", root / "timings.ns",
               "--vst3", vst3, "--default-state", "on", "--instances", "4",
               "--lane-output-prefix", root / "lane", "--block", "64", "--pace", "on",
               "--preroll", "2", "--deadline-telemetry", root / "deadlines.ns"]
        if sys.platform == "darwin":
            cmd.extend(["--metrics", root / "metrics.json"])
        env = os.environ.copy()
        env.pop("PULP_TRACE_PATH", None)
        result = subprocess.run(cmd, text=True, capture_output=True, timeout=60, env=env)
        if result.returncode:
            raise AssertionError(f"four-slot VST3 render failed: {result.stdout} {result.stderr}")
        if "vst3_instances=4 " not in result.stdout or "instance_gpu " in result.stdout:
            raise AssertionError(f"unexpected VST3 instance telemetry: {result.stdout}")
        if sys.platform == "darwin":
            metrics = json.loads((root / "metrics.json").read_text())
            if (metrics["plugin_instance_count"], metrics["headless_instance_count"]) != (4, 0):
                raise AssertionError(f"expected four VST3 slots and no headless hosts: {metrics}")
        lanes = [(root / f"lane-{i}.wav").read_bytes() for i in range(1, 5)]
        if any(len(data) != 44 + 4097 * 8 for data in lanes) or len(set(lanes)) != 4:
            raise AssertionError("expected four distinct, complete stereo lane renders")
        for name in ("timings.ns", "deadlines.ns"):
            if len((root / name).read_text().splitlines()) != 65:
                raise AssertionError(f"{name} must include the last partial block")
        slots = [line for line in result.stdout.splitlines() if line.startswith("vst3_slot ")]
        if len(slots) != 0:
            raise AssertionError(f"slots with their own inputs are not compared: {slots}")
        same = subprocess.run([*cmd[:cmd.index("--lane-output-prefix")],
                               *cmd[cmd.index("--lane-output-prefix") + 2:]],
                              text=True, capture_output=True, timeout=60, env=env)
        reported = [line.split() for line in same.stdout.splitlines() if line.startswith("vst3_slot ")]
        if same.returncode or [line[1] for line in reported] != ["index=1", "index=2", "index=3"] \
                or any(line[3] != "max_difference=0" for line in reported):
            raise AssertionError(f"expected three equal slots: {same.stdout} {same.stderr}")
        print("PASS: four independent VST3 slots, no headless model load, 65 callbacks")


def check_refusals(renderer: Path) -> None:
    """Rules that refuse an invocation before any model or plug-in is loaded."""
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        audio = root / "input.wav"
        with wave.open(str(audio), "wb") as wav:
            wav.setparams((2, 2, 48000, 0, "NONE", ""))
            wav.writeframes(bytes(4 * 256))
        saved = root / "saved.state"
        saved.write_bytes(b"state")
        outputs = [audio, root / "out.wav", root / "out.ns"]
        preset = [root / "absent.tonepreset", *outputs]
        model = [root / "absent.nam", *outputs]
        subdir = root / "nested"
        subdir.mkdir()
        first, second = root / "first", root / "second"
        first.write_bytes(b"keep both sidecars")
        os.link(first, second)
        cases = (
            ([*model, "--gate", "on"], "Expected --gate off"),
            ([*preset, "--gate", "off"], "--gate off applies only"),
            ([*model, "--gate", "off", "--vst3", root / "x.vst3", "--state", saved],
             "--gate off applies only"),
            ([*model, "--restore-headless-state", saved, "--thread-report", root / "out.wav"],
             "Conflicting output"),
            ([*model, "--thread-report", audio], "thread report names another file"),
            ([*model, "--vst3", root / "x.vst3", "--state", saved, "--thread-report", saved],
             "thread report names another file"),
            ([*model, "--thread-report", root / "out.wav"], "thread report names another file"),
        )
        # The input model is deliberately absent. Rejection must happen
        # before rendering, truncation, trace creation or any state export.
        timing = [*model, "--pace", "on", "--deadline-telemetry"]
        cases += (
            ([*timing, outputs[2]], "Conflicting output"),
            ([*timing, subdir / ".." / outputs[2].name], "Conflicting output"),
            ([*model[:-1], first, "--pace", "on", "--deadline-telemetry", second], "Conflicting output"),
            ([*timing, root / "lane-4.wav", "--instances", "4", "--lane-output-prefix", root / "lane"],
             "Conflicting output"),
            ([*timing, audio], "Cannot overwrite"),
        )
        if sys.platform != "win32":
            dangling = root / "dangling"
            dangling.symlink_to(outputs[2])
            cases += (([*timing, dangling], "Conflicting output"),)
        for arguments, reason in cases:
            result = subprocess.run([renderer, *arguments], text=True, capture_output=True,
                                    check=False, timeout=60)
            if result.returncode == 0 or reason not in result.stderr:
                raise AssertionError(f"expected refusal '{reason}': {result.stdout} {result.stderr}")
        if first.read_bytes() != b"keep both sidecars" or any(p.exists() for p in outputs[1:]):
            raise AssertionError("a refused render changed an output")
    print(f"PASS: {len(cases)} invocations refused")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--renderer", type=Path, required=True)
    parser.add_argument("--vst3", type=Path, help="TONE3000 bundle for the four-slot runtime regression")
    args = parser.parse_args()
    source = Path(__file__).with_name("render-model.cpp").read_text()
    if source.index("const ProcessSample after = ") > source.index("t3k::render::threadReport()"):
        raise AssertionError("process metrics must be sampled before the thread report is written")
    if "if (host && instanceCount > 1)" not in source:
        raise AssertionError("headless aggregation must guard the nullable host")
    if "if (plugin && instanceCount > 1)" not in source:
        raise AssertionError("VST3 aggregation must remain separate from headless aggregation")
    result = subprocess.run([str(args.renderer)], text=True, capture_output=True, check=False)
    if result.returncode != 2:
        raise AssertionError(f"usage invocation returned {result.returncode}, expected 2")
    usage = result.stdout + result.stderr
    for option in ("--vst3", "--instances <1..64>", "--lane-output-prefix"):
        if option not in usage:
            raise AssertionError(f"usage omits {option}")
    print("PASS: guarded host aggregation and multi-instance VST3 usage")
    check_refusals(args.renderer.resolve(strict=True))
    if args.vst3:
        check_slots(args.renderer.resolve(strict=True), args.vst3.resolve(strict=True))
    else:
        print("SKIP: pass --vst3 to exercise four real VST3 slots")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
