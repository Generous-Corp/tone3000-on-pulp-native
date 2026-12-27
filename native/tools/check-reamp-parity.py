#!/usr/bin/env python3
"""Compare offline reamp WAVs produced from the same inputs."""

import argparse
import array
import json
import math
import struct
import sys
from pathlib import Path


def samples(path, channels):
    format_fields = None
    data = None
    wav = path.read_bytes()
    if len(wav) < 12 or wav[:4] != b"RIFF" or wav[8:12] != b"WAVE":
        raise ValueError(f"{path}: expected RIFF WAVE")
    offset = 12
    while offset + 8 <= len(wav):
        kind, length = struct.unpack_from("<4sI", wav, offset)
        offset += 8
        end = offset + length
        if end > len(wav):
            raise ValueError(f"{path}: truncated WAV chunk")
        if kind == b"fmt " and length >= 16:
            format_fields = struct.unpack_from("<HHIIHH", wav, offset)
        elif kind == b"data":
            data = wav[offset:end]
        offset = end + length % 2
    frame_bytes = 4 * channels
    if (format_fields != (3, channels, 48000, 48000 * frame_bytes, frame_bytes, 32)
            or not data or len(data) % frame_bytes):
        raise ValueError(f"{path}: expected nonempty 48 kHz {channels}-channel float32 WAV")
    values = array.array("f")
    values.frombytes(data)
    if sys.byteorder != "little":
        values.byteswap()
    if not all(map(math.isfinite, values)):
        raise ValueError(f"{path}: nonfinite audio")
    return values


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cpu", type=Path)
    parser.add_argument("gpu", type=Path)
    parser.add_argument("--tracks", type=int, required=True)
    parser.add_argument("--frames", type=int, required=True)
    parser.add_argument("--channels", type=int, choices=(1, 2), default=1)
    parser.add_argument("--report-only", action="store_true",
                        help="report the residual without applying the -95 dBFS threshold")
    args = parser.parse_args()
    if min(args.tracks, args.frames) < 1:
        parser.error("tracks and frames must be positive")
    peaks = []
    try:
        for track in range(1, args.tracks + 1):
            name = f"{track}.wav"
            cpu = samples(args.cpu / name, args.channels)
            gpu = samples(args.gpu / name, args.channels)
            expected_samples = args.frames * args.channels
            if len(cpu) != expected_samples or len(gpu) != expected_samples:
                raise ValueError(f"{name}: invalid frame count")
            if not any(cpu) or (args.report_only and not any(gpu)):
                raise ValueError(f"{name}: silent audio")
            peaks.append(max(abs(a - b) for a, b in zip(cpu, gpu)))
    except (OSError, ValueError) as error:
        parser.exit(2, f"{error}\n")
    worst = max(peaks)
    peak_dbfs = 20 * math.log10(worst) if worst else None
    passed = peak_dbfs is None or peak_dbfs <= -95
    print(json.dumps({
        "tracks": args.tracks,
        "frames_per_track": args.frames,
        "worst_track": peaks.index(worst) + 1,
        "peak_residual": worst,
        "peak_residual_dbfs": peak_dbfs,
        "passed": passed,
    }))
    return 0 if passed or args.report_only else 1


if __name__ == "__main__":
    raise SystemExit(main())
