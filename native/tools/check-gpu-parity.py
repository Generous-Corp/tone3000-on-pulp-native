#!/usr/bin/env python3
"""Gate paced CPU/GPU renders from tone3000-render-model."""
import argparse
import math
import re
import struct
from pathlib import Path


def samples(path):
    wav = path.read_bytes()
    if len(wav) < 44 or wav[:4] != b"RIFF" or wav[8:16] != b"WAVEfmt ":
        raise ValueError(f"{path}: expected a renderer WAV")
    format_fields = struct.unpack_from("<IHHIIHH", wav, 16)
    if format_fields != (16, 3, 2, 48000, 384000, 8, 32) or wav[36:40] != b"data":
        raise ValueError(f"{path}: expected 48 kHz stereo float32")
    if struct.unpack_from("<II", wav, 36)[1] != len(wav) - 44 or (len(wav) - 44) % 8:
        raise ValueError(f"{path}: invalid WAV data length")
    return tuple(value for (value,) in struct.iter_unpack("<f", wav[44:]))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cpu_wave", type=Path)
    parser.add_argument("gpu_wave", type=Path)
    parser.add_argument("gpu_log", type=Path, help="stdout from the paced headless GPU render")
    parser.add_argument("--require-fallback", action="store_true",
                        help="require both GPU delivery and CPU deadline fallback")
    args = parser.parse_args()
    try:
        stats = re.findall(
            r"^gpu_blocks=(\d+) fallback_blocks=(\d+) completed_blocks=\d+ "
            r"recovery_reason=\d+ added_latency_samples=(\d+)$",
            args.gpu_log.read_text(), re.MULTILINE,
        )
        if len(stats) != 1:
            raise ValueError("expected one GPU delivery report")
        delivered, fallback, latency = map(int, stats[0])
        if delivered == 0 or latency == 0:
            raise ValueError("expected GPU delivery and positive latency")
        if args.require_fallback and fallback == 0:
            raise ValueError("expected CPU deadline fallback")
        if not args.require_fallback and fallback != 0:
            raise ValueError("expected zero CPU deadline fallbacks")
        cpu, gpu = samples(args.cpu_wave), samples(args.gpu_wave)
        if len(cpu) != len(gpu) or len(cpu) <= latency * 2:
            raise ValueError("expected equal render lengths with a nonempty aligned interval")
        if not all(map(math.isfinite, cpu)) or not all(map(math.isfinite, gpu)):
            raise ValueError("render contains nonfinite samples")
        if not any(cpu[:len(cpu) - latency * 2]):
            raise ValueError("CPU reference is silent")
        peak = max(abs(a - b) for a, b in zip(cpu, gpu[latency * 2:]))
        residual = 20 * math.log10(peak) if peak else -math.inf
    except (OSError, UnicodeError, ValueError) as error:
        parser.exit(2, f"{error}\n")
    print(f"{delivered} GPU blocks, {fallback} CPU fallbacks, "
          f"{latency} samples latency, {residual:.2f} dBFS peak residual")
    return 0 if residual <= -95 else 1


if __name__ == "__main__":
    raise SystemExit(main())
