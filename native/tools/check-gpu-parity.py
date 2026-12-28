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
    size, encoding, channels, rate, byte_rate, alignment, bits = struct.unpack_from("<IHHIIHH", wav, 16)
    if (size, encoding, channels, byte_rate, alignment, bits) != (16, 3, 2, rate * 8, 8, 32):
        raise ValueError(f"{path}: expected stereo float32")
    if rate not in (44100, 48000, 96000) or wav[36:40] != b"data":
        raise ValueError(f"{path}: expected renderer data at 44.1, 48 or 96 kHz")
    if (struct.unpack_from("<I", wav, 4)[0] != len(wav) - 8
            or struct.unpack_from("<I", wav, 40)[0] != len(wav) - 44 or (len(wav) - 44) % 8):
        raise ValueError(f"{path}: invalid WAV data length")
    return rate, tuple(value for (value,) in struct.iter_unpack("<f", wav[44:]))


def aligned_residual(cpu_wave, gpu_wave, shift, skip, expected_rate, expected_frames=None):
    cpu_rate, cpu = samples(cpu_wave)
    gpu_rate, gpu = samples(gpu_wave)
    if cpu_rate != gpu_rate or cpu_rate != expected_rate:
        raise ValueError("render rates differ from the expected host rate")
    if ((expected_frames is not None and len(cpu) != expected_frames * 2)
            or len(cpu) != len(gpu) or len(cpu) <= (skip + shift) * 2):
        raise ValueError("expected equal render lengths with a nonempty aligned interval")
    if not all(map(math.isfinite, cpu)) or not all(map(math.isfinite, gpu)):
        raise ValueError("render contains nonfinite samples")
    stop = len(cpu) - shift * 2
    reference = cpu[skip * 2:stop]
    candidate = gpu[(skip + shift) * 2:]
    if not any(reference) or not any(candidate):
        raise ValueError("comparison interval contains a silent render")
    peak = 0.0
    peak_sample = skip * 2
    squared = 0.0
    outside_tolerance = 0
    for sample, (expected, actual) in enumerate(zip(reference, candidate), start=skip * 2):
        error = abs(expected - actual)
        squared += error * error
        outside_tolerance += error > MAX_RESIDUAL
        if error > peak:
            peak, peak_sample = error, sample
    return peak, math.sqrt(squared / len(reference)), peak_sample, outside_tolerance, stop // 2


def render_metadata(log):
    rows = re.findall(r"^host_rate=(\d+) total_latency_samples=(\d+) gpu_stages=(\d+) "
                      r"reference_chain_delay=(\d+)$", log, re.MULTILINE)
    if len(rows) != 1:
        raise ValueError("expected one headless render latency report")
    return tuple(map(int, rows[0]))


def dbfs(value):
    return 20 * math.log10(value) if value else -math.inf


def reject_dropouts(log):
    # A dropout in any lane fails the run, even when a concealed waveform
    # matches, the caller skipped that interval or requested true fallbacks.
    for key, count in re.findall(r"\b((?:total_)?(?:dropout_blocks|protected_cpu_blocks)|"
                                 r"double_miss|shadow_double_miss_blocks)=([0-9]+)\b", log):
        if int(count):
            raise ValueError(f"GPU dropout or protected CPU delivery: {key}={count}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cpu_wave", type=Path)
    parser.add_argument("gpu_wave", type=Path)
    parser.add_argument("gpu_log", type=Path, help="stdout from the paced headless GPU render")
    parser.add_argument("--require-fallback", action="store_true",
                        help="require both GPU delivery and CPU deadline fallback")
    parser.add_argument("--lanes", nargs=2, metavar=("CPU_PREFIX", "GPU_PREFIX"),
                        help="also check every lane written by --lane-output-prefix")
    parser.add_argument("--reference-log", type=Path,
                        help="stdout from a CPU --reference-chain-delay render, compared without a host shift")
    parser.add_argument("--expect-stages", type=int, help="expected GPU stage count (default 1 with --reference-log)")
    parser.add_argument("--skip-frames", type=int, default=0, help="exclude a matched startup interval")
    args = parser.parse_args()
    if (args.expect_stages is not None and args.expect_stages < 1) or args.skip_frames < 0:
        parser.error("stage count must be positive and skip frames must be nonnegative")
    try:
        log = args.gpu_log.read_text()
        reject_dropouts(log)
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
        rate = 48000
        shift = latency
        expected_stages = args.expect_stages or 1
        chain_delay = 384 * expected_stages
        if args.reference_log:
            rate, total, stages, gpu_reference = render_metadata(log)
            cpu_rate, baseline, cpu_stages, cpu_reference = render_metadata(args.reference_log.read_text())
            expected = (chain_delay * rate + 24000) // 48000
            if (rate != cpu_rate or cpu_stages or gpu_reference or stages != expected_stages
                    or cpu_reference != chain_delay or latency != expected or total != baseline + expected):
                raise ValueError("unexpected rate, stage count, reference delay or reported host latency")
            shift = 0
        elif args.expect_stages is not None and latency != chain_delay:
            raise ValueError("unexpected 48 kHz GPU latency")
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
        residuals = [aligned_residual(cpu, gpu, shift, args.skip_frames, rate) for cpu, gpu in pairs]
    except (OSError, UnicodeError, ValueError) as error:
        parser.exit(2, f"{error}\n")
    print(f"{delivered} GPU blocks, {fallback} CPU fallbacks, {latency} host samples latency")
    for lane, (peak, rms, peak_sample, outside_tolerance, stop) in enumerate(residuals, start=1):
        frame, channel = divmod(peak_sample, 2)
        print(f"Lane {lane}, reference frames [{args.skip_frames}, {stop}), "
              f"peak {dbfs(peak):.2f} dBFS at frame {frame} ({frame / rate:.6f} s), "
              f"channel {channel + 1}, RMS {dbfs(rms):.2f} dBFS, "
              f"{outside_tolerance} samples above {MAX_RESIDUAL_DBFS} dBFS")
    return int(any(result[3] for result in residuals))


if __name__ == "__main__":
    raise SystemExit(main())
