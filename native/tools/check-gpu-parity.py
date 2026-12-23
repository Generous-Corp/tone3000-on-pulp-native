#!/usr/bin/env python3
"""Gate paced CPU/GPU renders from tone3000-render-model."""
import argparse
import math
import re
import struct
from pathlib import Path


MAX_RESIDUAL_DBFS = -95
MAX_RESIDUAL = 10 ** (MAX_RESIDUAL_DBFS / 20)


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


def aligned_residual(cpu_wave, gpu_wave, latency):
    cpu, gpu = samples(cpu_wave), samples(gpu_wave)
    if len(cpu) != len(gpu) or len(cpu) <= latency * 2:
        raise ValueError("expected equal render lengths with a nonempty aligned interval")
    if not all(map(math.isfinite, cpu)) or not all(map(math.isfinite, gpu)):
        raise ValueError("render contains nonfinite samples")
    if not any(cpu[:len(cpu) - latency * 2]):
        raise ValueError("CPU reference is silent")
    peak = 0.0
    peak_sample = 0
    outside_tolerance = 0
    for sample, (reference, candidate) in enumerate(zip(cpu, gpu[latency * 2:])):
        error = abs(reference - candidate)
        outside_tolerance += error > MAX_RESIDUAL
        if error > peak:
            peak, peak_sample = error, sample
    return (20 * math.log10(peak) if peak else -math.inf), peak_sample, outside_tolerance


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cpu_wave", type=Path)
    parser.add_argument("gpu_wave", type=Path)
    parser.add_argument("gpu_log", type=Path, help="stdout from the paced headless GPU render")
    parser.add_argument("--require-fallback", action="store_true",
                        help="require both GPU delivery and CPU deadline fallback")
    parser.add_argument("--lanes", nargs=2, metavar=("CPU_PREFIX", "GPU_PREFIX"),
                        help="also check every lane written by --lane-output-prefix")
    args = parser.parse_args()
    try:
        log = args.gpu_log.read_text()
        stats = re.findall(
            r"^gpu_blocks=(\d+) fallback_blocks=(\d+) completed_blocks=\d+ "
            r"recovery_reason=\d+ added_latency_samples=(\d+)$",
            log, re.MULTILINE,
        )
        if len(stats) != 1:
            raise ValueError("expected one GPU delivery report")
        delivered, fallback, latency = map(int, stats[0])
        if delivered == 0 or latency == 0:
            raise ValueError("expected GPU delivery and positive latency")
        pairs = [(args.cpu_wave, args.gpu_wave)]
        summary = re.findall(
            r"^instances=(\d+) gpu_instances=(\d+) total_gpu_blocks=(\d+) "
            r"total_fallback_blocks=(\d+) callback_overruns=\d+$",
            log, re.MULTILINE,
        )
        if args.lanes:
            if len(summary) != 1:
                raise ValueError("expected one aggregate delivery report for lane renders")
            instances, active, delivered, fallback = map(int, summary[0])
            if instances < 2 or active != instances or delivered == 0:
                raise ValueError("expected active GPU delivery across the benchmark instances")
            cpu_prefix, gpu_prefix = args.lanes
            pairs.extend((Path(f"{cpu_prefix}-{lane}.wav"), Path(f"{gpu_prefix}-{lane}.wav"))
                         for lane in range(2, instances + 1))
        if args.require_fallback and fallback == 0:
            raise ValueError("expected CPU deadline fallback")
        if not args.require_fallback and fallback != 0:
            raise ValueError("expected zero CPU deadline fallbacks")
        residuals = [aligned_residual(cpu, gpu, latency) for cpu, gpu in pairs]
        worst_lane = max(range(len(residuals)), key=lambda lane: residuals[lane][0])
        residual, peak_sample, outside_tolerance = residuals[worst_lane]
    except (OSError, UnicodeError, ValueError) as error:
        parser.exit(2, f"{error}\n")
    print(f"{delivered} GPU blocks, {fallback} CPU fallbacks, "
          f"{latency} samples latency, {residual:.2f} dBFS peak residual")
    if args.lanes:
        print(f"Checked {len(pairs)} lanes. Worst aligned residual on lane {worst_lane + 1}.")
    if outside_tolerance:
        frame, channel = divmod(peak_sample, 2)
        print(f"Peak at CPU frame {frame} ({frame / 48000:.6f} s), channel {channel + 1}. "
              f"{outside_tolerance} samples on the worst lane exceed {MAX_RESIDUAL_DBFS} dBFS.")
    return int(outside_tolerance != 0)


if __name__ == "__main__":
    raise SystemExit(main())
