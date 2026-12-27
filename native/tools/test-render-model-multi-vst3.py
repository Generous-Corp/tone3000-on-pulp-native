#!/usr/bin/env python3
"""Regression checks for the multi-instance VST3 diagnostic path.

The runtime path needs a real VST3 bundle and audio fixture. Keep the null-host
regression executable-independent by asserting the final headless aggregation is
guarded and then verify the built tool advertises the multi-instance options.
"""
from __future__ import annotations

import argparse
import subprocess
from pathlib import Path


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--renderer", type=Path, required=True)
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
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
