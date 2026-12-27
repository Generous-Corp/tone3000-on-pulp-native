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
        print("PASS: four independent VST3 slots, no headless model load, 65 callbacks")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--renderer", type=Path, required=True)
    parser.add_argument("--vst3", type=Path, help="TONE3000 bundle for the four-slot runtime regression")
    args = parser.parse_args()
    source = Path(__file__).with_name("render-model.cpp").read_text()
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
    if args.vst3:
        check_slots(args.renderer.resolve(strict=True), args.vst3.resolve(strict=True))
    else:
        print("SKIP: pass --vst3 to exercise four real VST3 slots")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
