#!/usr/bin/env python3
"""Qualify pinned A1 headless rates only. No live host or plug-in is exercised.

Pass the renderer, rig checker, A1 model and a fresh dedicated output directory.
Use --instance-matrix to also run fresh CPU/GPU/GPU/CPU trials at every rate
and 32/64/128 host frames, with one and four instances of the same A1 model.
New GPU captures require one Worker snapshot per instance after the last
callback. The renderer reads before teardown without waiting for a worker drain.
This measures paced headless delivery, not physical GPU execution or DAW load.
A rerun invalidates summary.json before preflight and refuses to reuse evidence.
Only a complete pass publishes summary.json. Failures retain diagnostic.json.
"""
import argparse
import hashlib
import io
import json
import math
import os
import re
import runpy
import struct
import subprocess
import tempfile
import wave
import zlib
from pathlib import Path

HERE = Path(__file__).resolve()
MATRIX = HERE.with_name("compare-hosted-gpu.py")
helpers = runpy.run_path(str(MATRIX))
parity = helpers["PARITY"]
sha256 = helpers["sha256"]
BLOCK = 128
DELAY = 384
# Two seconds of audio at the 48 kHz model rate, independent of host block size.
MODEL_BLOCKS = 2 * 48000 // BLOCK
DUE = MODEL_BLOCKS - 2
# Stable TONE3000 ParamIDs from Processor.hpp. A well-formed PULP store
# alone does not establish that all controls survived the round trip.
CONTROL_IDS = frozenset((
    1368695258, 3452570371, 3572886496, 2784553974, 1189775548, 2725861418,
    2906145586, 826871130, 3875328266, 3501274088, 606831207, 3963902915,
    2093167243, 1808038041, 1919790731, 2316169968, 828380740, 1765218981,
    2284269741, 2254188278, 1682732260, 3362729510, 3727215423, 3851596490,
    1722843577, 2054950105,
))
# These are the renderer's reported host PDC values. CPU includes the
# reference-chain-delay flag in its render, while GPU reports the complete
# one-stage host latency.
PDC = {
    44100: {"cpu": 29, "gpu": 382},
    48000: {"cpu": 0, "gpu": 384},
    96000: {"cpu": 76, "gpu": 844},
}
# The saved rig uses three stages. Round the combined delay once at 44.1 kHz.
STATE = [(48000, 3, 1152), (44100, 3, 1087), (88200, 0, 42),
         (96000, 3, 2380), (48000, 3, 1152)]

# Pinned A1 response relative to *effective* host latency. Each tuple is
# (model peak lag, signed peak, L2 norms before the peak and in five decay
# bands, signed sums in those same bands). The 96 kHz response constants
# below come from the corrected M3 device receipt.
RESPONSE_96_POSITIVE = (63, 0.33971277, (0.758409, 1.598881, 1.045114, 0.228040, 0.020546, 0.000280),
                        (-1.602680, -8.434910, 13.183503, -3.529440, -0.090427, -0.021797))
RESPONSES = {
    44100: (
        (44, -0.2947850, (0.909686, 1.14769, 0.729528, 0.272480, 0.025954, 0.001660),
         (-0.09823, -0.54873, 4.5023, -3.0531, -0.49189, -0.08715)),
        (29, -0.3040151, (0.611698, 1.55077, 0.720738, 0.312370, 0.054024, 0.003405),
         (2.3088, -9.7315, 11.067, -2.2804, -1.2401, 0.17882)),
        (43, -0.2959079, (0.865942, 1.24810, 0.704911, 0.288011, 0.028484, 0.001632),
         (0.12625, 0.07104, 3.9100, -3.1102, -0.61507, -0.08567))),
    48000: (
        (48, -0.3014844, (0.919211, 1.16600, 0.793134, 0.274034, 0.025967, 0.001708),
         (0.12378, -1.3926, 5.1727, -3.1261, -0.46135, -0.09360)),
        (32, -0.3092789, (0.640718, 1.56558, 0.691258, 0.297157, 0.051078, 0.003092),
         (2.3711, -9.845, 10.838, -2.0068, -1.2190, 0.16943)),
        (48, -0.3030373, (0.926709, 1.23673, 0.765511, 0.295014, 0.028512, 0.001878),
         (0.03753, -0.21446, 4.4664, -3.3105, -0.57211, -0.10288))),
    96000: (
        RESPONSE_96_POSITIVE,
        (65, -0.3367666, (0.770540, 1.393645, 0.342001, 0.153716, 0.020680, 0.001215),
         (2.010426, -1.413506, 0.768480, -0.267444, -0.666180, -0.094170)),
        (64, 0.32495168, (0.865220, 1.647687, 1.163357, 0.281020, 0.025883, 0.000887),
         (-1.121354, -8.690332, 14.223441, -4.403905, -0.264571, -0.068732))),
}
DECAY_MS = (5, 25, 50, 100, 250)
DECAY_LIMITS = (0.31, 0.11, 0.03, 0.0035, 0.00015)
DECAY_LIMITS_BY_RATE = {
    44100: DECAY_LIMITS,
    48000: DECAY_LIMITS,
    96000: (0.33, 0.11, 0.03, 0.0035, 0.00015),
}
# Signed sums are calibrated against all three impulses on both channels.
# The other rates retain the original fixed limit for every response band.
SIGNED_SUM_TOLERANCES_BY_RATE = {
    44100: (0.005,) * 6,
    48000: (0.005,) * 6,
    96000: (0.00001, 0.00005, 0.00002, 0.0002, 0.00005, 0.00005),
}
# The final Metal response's 5–25 ms sum differs by 0.000038955. Keep
# the startup and CPU limits separate from this measured interval.
FINAL_96_GPU_SUM_LIMITS = (0.00001, 0.00005, 0.00005, 0.0002, 0.00005, 0.00005)
TAIL_QUIET_LIMIT = {44100: 0.0000096, 48000: 0.000001, 96000: 0.0000018}
PRE_RESPONSE_LIMIT = {44100: 0.0004, 48000: 0.0004, 96000: 0.0008}


def stimulus(rate):
    if rate not in PDC:
        raise ValueError(f"unsupported rate: {rate}")
    first = (rate // 10, 8000)
    return first, (rate // 2 - 3, -10000), (rate - 1, 11000)


def impulse(path, rate):
    events = stimulus(rate)
    signal = bytearray(2 * rate * 4)
    for frame, value in events:
        struct.pack_into("<hh", signal, 4 * frame, value, value // 2)
    stream = io.BytesIO()
    with wave.open(stream, "wb") as audio:
        audio.setparams((2, 2, rate, 2 * rate, "NONE", ""))
        audio.writeframes(signal)
    data = stream.getvalue()
    with path.open("xb") as output:
        output.write(data)
    return hashlib.sha256(data).hexdigest()


def check_state(log):
    expected = [f"{rate} Hz: GPU request retained, {stages} prepared GPU stages, PDC {pdc}"
                for rate, stages, pdc in STATE]
    if log.splitlines() != expected:
        raise ValueError("unexpected saved-state sequence, GPU request, stage count or PDC")
    return expected


def cxx_time_ns(frame, rate):
    # render-model.cpp uses duration_cast<Clock::duration> on a positive
    # duration<double>. Clock::duration is nanoseconds on the supported hosts.
    return int(float(frame) / rate * 1_000_000_000)


def callback_budget_ns(frame, count, rate):
    # frameTime() rounds both endpoints separately. This differs by one
    # nanosecond from floor(count * 1e9 / rate) on some 44.1 kHz rows.
    return cxx_time_ns(frame + count, rate) - cxx_time_ns(frame, rate)


def shadow_reports(log, instances):
    """Extract the one-stage A1 snapshots, keeping unhealthy counts for diagnosis."""
    lines = log.splitlines()
    end = len(lines) - (instances + 1 if instances > 1 else 0)
    start = end - instances
    if start < 4:
        raise ValueError("missing shadow reports")
    snapshots = []
    for index, line in enumerate(lines[start:end]):
        match = re.fullmatch(
            rf"shadow index={index} stage=0 mode=(worker|inline|none) "
            r"inline_cost_total_pct=([0-9]+(?:\.[0-9]+)?(?:e[+-]?[0-9]+)?) "
            r"delivered=([0-9]+) late=([0-9]+) double_miss=([0-9]+) "
            r"input_dropped=([0-9]+) resyncs=([0-9]+) "
            r"worker_interactive_qos=(?P<worker>0|1|unavailable) "
            r"(?:transport_worker=(?P<thread>realtime|sdk_fallback|none|unavailable) )?"
            r"render_thread_qos=(?P<render>user_interactive|user_initiated|default|utility|background|"
            r"unspecified|unknown|unavailable)", line)
        if not match or not math.isfinite(float(match[2])):
            raise ValueError(f"malformed or missing shadow report for instance {index}")
        counters = dict(zip(("delivered", "late", "double_miss", "input_dropped", "resyncs"),
                            map(int, match.groups()[2:7])))
        worker_qos = {"0": False, "1": True, "unavailable": None}[match["worker"]]
        if snapshots and match["render"] != snapshots[0]["render_thread_qos"]:
            raise ValueError("inconsistent render thread QoS in one callback loop")
        snapshots.append(dict(index=index, mode=match[1], inline_cost_total_pct=float(match[2]),
                              worker_interactive_qos=worker_qos, transport_worker=match["thread"],
                              render_thread_qos=match["render"],
                              **counters))
    return "\n".join(lines[:start] + lines[end:]), snapshots


def delivery_row(line, prefix, keys, *, protection=False, aggregate=False):
    """Parse the renderer's actual counters, including a complete protection pair."""
    fields = keys.split()
    if protection:
        suffix = "total_" if aggregate else ""
        if f" {suffix}dropout_blocks=" in line:
            fields.extend((suffix + "dropout_blocks", suffix + "protected_cpu_blocks"))
    pattern = prefix + " ".join(key + r"=(0|[1-9][0-9]*)" for key in fields)
    match = re.fullmatch(pattern, line)
    if not match:
        raise ValueError(f"malformed delivery row: {line!r}")
    return dict(zip(fields, map(int, match.groups())))


def parse_renderer_reports(log, rate, mode, instances):
    """Reject malformed reports. Preserve well-formed failed deliveries for diagnosis."""
    if rate not in PDC or mode not in PDC[rate]:
        raise ValueError(f"unsupported rate or mode: {rate} {mode}")
    gpu = mode == "gpu"
    if instances not in (1, 4):
        raise ValueError(f"unexpected instance count: {instances}")
    latency = "host_rate total_latency_samples gpu_stages reference_chain_delay"
    fields = ["scheduled_deadline_misses max_callback_start_delay_ns max_completion_lateness_ns",
              "callback_overruns", latency]
    if gpu:
        fields.append("gpu_blocks fallback_blocks completed_blocks recovery_reason added_latency_samples")
    lines = log.splitlines()
    if instances == 4:
        # Keep the repeated overrun count for comparison with the paced
        # header. validate_telemetry rejects late trials and retains their logs.
        delivery = lines[-(instances + 1):]
        lines = lines[:-(instances + 1)]
    # Newer diagnostic renderers finish the worker before reporting counters.
    # Accept only the complete older schema or the complete settled schema.
    settled = lines[2:3] == ["diagnostics_settled=1"]
    if settled:
        del lines[2]
        if gpu:
            transport = delivery_row(
                lines.pop(), "transport ", "missed_blocks worker_output_blocks silence_blocks "
                "priming_blocks invalid_blocks shadow_delivered_blocks shadow_late_blocks "
                "shadow_double_miss_blocks")
    if len(lines) != len(fields):
        raise ValueError("missing or extra renderer reports")
    stats = dict(instances=instances, diagnostics_settled=settled)
    for keys, line in zip(fields, lines):
        if keys.startswith("gpu_blocks "):
            stats.update(delivery_row(line, "", keys, protection=True))
        else:
            match = re.fullmatch(" ".join(key + r"=([0-9]+)" for key in keys.split()), line)
            if not match:
                raise ValueError(f"expected {keys}, got {line!r}")
            stats.update(zip(keys.split(), map(int, match.groups())))
    if settled and gpu:
        stats["transport"] = transport
    if instances == 4:
        stats["instance_delivery"] = [
            delivery_row(line, "instance_gpu ", "index stages blocks fallback", protection=gpu)
            for line in delivery[:-1]]
        stats["aggregate_delivery"] = delivery_row(
            delivery[-1], "", "instances gpu_instances total_gpu_blocks total_fallback_blocks callback_overruns",
            protection=gpu, aggregate=True)
    expected_pdc = PDC[rate][mode]
    expected = (rate, expected_pdc, int(gpu), 0 if gpu else DELAY)
    if tuple(stats[key] for key in latency.split()) != expected:
        raise ValueError("unexpected host rate, PDC, stage count or chain delay")
    return stats


def validate_delivery_rows(stats):
    # The renderer emits the extra fields only after protection has tripped.
    if "dropout_blocks" in stats:
        raise ValueError("invalid GPU delivery: protected primary")
    if "transport" in stats and any(value != (2 if key == "priming_blocks" else 0)
                                    for key, value in stats["transport"].items()):
        raise ValueError("missing or unhealthy settled transport report")
    if stats["instances"] == 4:
        gpu = stats["gpu_stages"]
        due = DUE * gpu
        expected = [dict(index=i, stages=gpu, blocks=due, fallback=0) for i in range(4)]
        total = dict(instances=4, gpu_instances=4 * gpu, total_gpu_blocks=4 * due,
                     total_fallback_blocks=0, callback_overruns=stats["callback_overruns"])
        if stats["instance_delivery"] != expected or stats["aggregate_delivery"] != total:
            raise ValueError("invalid GPU delivery: unexpected per-instance or aggregate delivery report")
    return stats


def renderer_reports(log, rate, mode, instances=1):
    parity["reject_dropouts"](log)
    return validate_delivery_rows(parse_renderer_reports(log, rate, mode, instances))


def validate_primary_delivery(stats):
    rate = stats["host_rate"]
    if stats["gpu_stages"]:
        # The GPU transport runs at the 48 kHz model rate after host conversion.
        if (stats["gpu_blocks"] != DUE or stats["fallback_blocks"] or stats["recovery_reason"]
                or not stats["gpu_blocks"] <= stats["completed_blocks"] <= MODEL_BLOCKS
                or stats["added_latency_samples"] != stats["total_latency_samples"] - PDC[rate]["cpu"]):
            raise ValueError(f"invalid GPU delivery or latency: {stats}")
    return stats


def validate_telemetry(stats, timing, deadline, block=BLOCK):
    validate_primary_delivery(stats)
    return validate_callback_timing(stats, timing, deadline, block)


def validate_callback_timing(stats, timing, deadline, block):
    rate = stats["host_rate"]
    durations = timing.read_text().splitlines()
    rows = deadline.read_text().splitlines()
    frames = 2 * rate
    expected_count = (frames + block - 1) // block
    if len(durations) != expected_count or len(rows) != expected_count:
        raise ValueError("wrong number of callback timings or deadlines")
    slacks, budgets, starts = [], [], []
    for i, (duration, row) in enumerate(zip(durations, rows)):
        frame = i * block
        count = min(block, frames - frame)
        match = re.fullmatch(r"([0-9]+) (-?[0-9]+) ([0-9]+) (-?[0-9]+)", row)
        if not match or not re.fullmatch("[0-9]+", duration):
            raise ValueError(f"invalid callback telemetry at block {i}")
        elapsed, start, budget, slack = map(int, match.groups())
        # This harness only runs normal paced callbacks, never intentional bursts.
        if (elapsed != int(duration) or elapsed <= 0 or start < 0
                or budget != callback_budget_ns(frame, count, rate)
                or slack != budget - start - elapsed):
            raise ValueError(f"inconsistent callback deadline at block {i}")
        # The overrun counter uses unrounded block duration, unlike frameTime.
        if slack < 0 or elapsed * rate > count * 1_000_000_000:
            raise ValueError(f"late callback at block {i}")
        slacks.append(slack)
        budgets.append(budget)
        starts.append(start)
    if stats["max_callback_start_delay_ns"] != max(starts):
        raise ValueError("maximum callback start delay disagrees with deadlines")
    if stats["scheduled_deadline_misses"] or stats["max_completion_lateness_ns"] or stats["callback_overruns"]:
        raise ValueError(f"late callback: {stats}")
    stats["callback_count"] = expected_count
    stats["callback_p95_ns"] = helpers["percentile"](list(map(int, durations)), .95)
    stats["callback_max_ns"] = max(map(int, durations))
    stats["callback_budget_ns"] = budgets
    stats["minimum_callback_slack_ns"] = min(slacks)
    return stats


def response_bands(lane, start, peak, rate, label):
    # Include every post-peak sample, even during the initial decay. The
    # absolute limits catch isolated spikes, the norms catch missing decay.
    edges = [peak + 1] + [peak + round(rate * ms / 1000) for ms in DECAY_MS]
    norms, sums = [], []
    for left, right, limit in [(start, peak, 0.35), *zip(edges, edges[1:], DECAY_LIMITS_BY_RATE[rate])]:
        band = lane[left:right]
        if max(map(abs, band)) > limit:
            raise ValueError(f"{label}: response exceeds envelope in [{left}, {right})")
        norms.append(math.sqrt(sum(value * value for value in band)))
        sums.append(sum(band))
    return norms, sums, edges[-1]


def event(path, rate, mode, stats):
    inputs = stimulus(rate)
    actual_rate, samples = parity["samples"](path)
    if actual_rate != rate or len(samples) != 4 * rate or not all(map(math.isfinite, samples)):
        raise ValueError(f"{path.name}: unexpected render rate, length or nonfinite samples")
    if not stats or mode not in PDC[rate]:
        raise ValueError(f"{path.name}: missing latency report or invalid mode")
    pdc = stats["total_latency_samples"]
    reference = stats["reference_chain_delay"]
    if pdc != PDC[rate][mode] or reference != (DELAY if mode == "cpu" else 0):
        raise ValueError(f"{path.name}: unexpected reported PDC or reference delay")
    # Positive std::lround, converting the CPU-only 48 kHz delay exactly once.
    reference_host = (reference * rate + 24000) // 48000
    # Only the native-rate path has a guaranteed zero-filled delay line
    # with no resampler. Check both channels before comparing waveforms.
    if rate == 48000 and any(samples[:2 * DELAY]):
        raise ValueError(f"{path.name}: {mode} startup silence violated in the first {DELAY} frames")
    lanes = samples[::2], samples[1::2]
    events = []
    previous_stop = 0
    for index, (frame, level) in enumerate(inputs):
        lag, amplitude, expected_norms, expected_sums = RESPONSES[rate][index]
        onset = frame + pdc + reference_host
        start, stop = onset - 12, onset + round(rate * 0.003)
        channels = []
        for channel, lane in enumerate(lanes):
            label = f"{path.name}: {mode} impulse {index + 1} channel {channel + 1}"
            peak = max(range(start, stop), key=lambda i: abs(lane[i]))
            measured = peak - frame - lag
            if measured - reference_host != pdc or abs(lane[peak] - amplitude) > abs(amplitude) * 0.01:
                raise ValueError(f"{label}: position or amplitude mismatch at {peak} ({lane[peak]})")
            if max(map(abs, lane[previous_stop:start])) > (0.0015 if index == 0 else PRE_RESPONSE_LIMIT[rate]):
                raise ValueError(f"{label}: unexpected energy before response")
            norms, sums, decay_stop = response_bands(lane, start, peak, rate, label)
            for band, (actual, expected) in enumerate(zip(norms, expected_norms)):
                if not math.isclose(actual, expected, rel_tol=0.01, abs_tol=0.00002):
                    raise ValueError(f"{label}: response norm mismatch in band {band}: {actual} vs {expected}")
            tolerances = (FINAL_96_GPU_SUM_LIMITS
                          if rate == 96000 and mode == "gpu" and index == len(inputs) - 1
                          else SIGNED_SUM_TOLERANCES_BY_RATE[rate])
            for band, (actual, expected, tolerance) in enumerate(zip(sums, expected_sums, tolerances)):
                if abs(actual - expected) > tolerance:
                    raise ValueError(f"{label}: signed sum mismatch in band {band}: {actual} vs {expected}")
            channels.append(dict(peak_frame=peak, peak_amplitude=lane[peak],
                                 response_norms=norms, response_sums=sums,
                                 measured_latency=measured, measured_pdc=measured - reference_host))
        previous_stop = decay_stop
        events.append(dict(input_frame=frame, input_pcm16=[level, level // 2], model_peak_lag=lag,
                           peak_window=[start, stop], channels=channels))

    if any(abs(left - right) > 0.00002 for left, right in zip(*lanes)):
        raise ValueError(f"{path.name}: channel mismatch")
    tail = []
    for channel, lane in enumerate(lanes):
        terminal_peak = max(map(abs, lane[previous_stop:]))
        if terminal_peak > TAIL_QUIET_LIMIT[rate]:
            raise ValueError(f"{path.name}: channel {channel + 1} tail is not quiet")
        tail.append(dict(channel=channel + 1, terminal_peak=terminal_peak,
                         tail_quiet_limit=TAIL_QUIET_LIMIT[rate]))
    return dict(events=events, reported_pdc=pdc, reference_host_frames=reference_host,
                tail_start_frame=events[-1]["channels"][0]["peak_frame"] + 1,
                settled_start_frame=previous_stop, tail=tail)


def residual(cpu, gpu, rate):
    peak, rms, sample, outside, stop = parity["aligned_residual"](
        cpu, gpu, 0, 0, rate, expected_frames=2 * rate)
    if outside or stop != 2 * rate:
        raise ValueError(f"full render residual {peak} at frame {sample // 2}, {outside} outside tolerance")
    return dict(compared_frames=stop, peak_residual=peak, rms_residual=rms,
                limit_dbfs=parity["MAX_RESIDUAL_DBFS"])


def compare(cpu, gpu, rate, cpu_stats, gpu_stats):
    result = residual(cpu, gpu, rate)
    cpu_events = event(cpu, rate, "cpu", cpu_stats)
    gpu_events = event(gpu, rate, "gpu", gpu_stats)
    if cpu_events["reported_pdc"] + cpu_events["reference_host_frames"] != gpu_events["reported_pdc"]:
        raise ValueError("effective CPU and GPU delays disagree")
    return dict(**result, zero_input_frames=rate, impulse_response={"cpu": cpu_events, "gpu": gpu_events})


def validate_seed(seed, mode, model_bytes):
    # HeadlessHost::save_state wraps the parameter store and TONE3000 rig
    # in a PLST v1 envelope. Check the entire single-block rig, including
    # the private model stem, normalization, GPU request and embedded asset.
    def valid_crc(blob):
        return struct.pack("<I", zlib.crc32(blob[:-4])) == blob[-4:]

    if mode not in ("cpu", "gpu"):
        raise ValueError(f"unsupported seed mode: {mode}")
    if len(seed) < 20:
        raise ValueError("truncated seed")
    magic, version, size, rig_size = struct.unpack_from("<4sIII", seed)
    if (magic != b"PLST" or version != 1 or size < 16 or len(seed) != 20 + size + rig_size
            or not valid_crc(seed)):
        raise ValueError("invalid PLST seed")
    store = seed[16:16 + size]
    magic, version, count = struct.unpack_from("<4sII", store)
    if (magic != b"PULP" or version != 1 or count != len(CONTROL_IDS)
            or size != 16 + count * 8 or not valid_crc(store)):
        raise ValueError("invalid seed parameter store")
    remaining = set(CONTROL_IDS)
    for param_id, value in struct.iter_unpack("<If", store[12:-4]):
        if param_id not in remaining or not math.isfinite(value) or not 0 <= value <= 1:
            raise ValueError(f"invalid seed parameter {param_id}: duplicate, unknown or out of range")
        remaining.remove(param_id)
    request = b"T3G1" if mode == "gpu" else b"T3G0"
    names = struct.pack("<4sII2sI", b"T3N1", 1, 2, b"a1", 0)
    block = struct.pack("<4sIBffffII", b"T3R4", 1, 0, 0.5, 0.5, -1.0, 0.0, 1, len(model_bytes))
    if seed[16 + size:-4] != request + names + block + model_bytes:
        raise ValueError(f"unexpected {mode} seed rig, GPU request or model")
    return hashlib.sha256(store).hexdigest()


def file_identity(path):
    path = Path(path)
    if path.is_symlink() or not path.is_file():
        raise ValueError(f"missing or linked executable/input: {path}")
    stat = path.stat()
    return {"path": str(path), "device": stat.st_dev, "inode": stat.st_ino,
            "size": stat.st_size, "ctime_ns": stat.st_ctime_ns, "sha256": sha256(path)}


def isolated_impulse(path, rate, lane):
    """Use float32 for both the four-instance input and isolated controls."""
    if lane not in (1, 2, 3, 4):
        raise ValueError(f"unsupported isolated lane: {lane}")
    # Match render-model's gains (1, 7/8, 6/8, 5/8). With PCM16 the last
    # right-hand sample (5500) would round differently for lanes 2 and 4.
    # Every scaled value here is exact in binary32.
    gain = (9 - lane) / 8
    data = bytearray(2 * rate * 8)
    for frame, value in stimulus(rate):
        pair = [sample / 32768 * gain for sample in (value, value // 2)]
        struct.pack_into("<ff", data, frame * 8, *pair)
    header = struct.pack("<4sI8sIHHIIHH4sI", b"RIFF", len(data) + 36, b"WAVEfmt ",
                         16, 3, 2, rate, rate * 8, 8, 32, b"data", len(data))
    with path.open("xb") as output:
        output.write(header + data)
    return hashlib.sha256(header + data).hexdigest()


def compare_instances(rate, count, renders, controls):
    expected_controls = 4 if count == 4 else 0
    if (count not in (1, 4) or len(renders) != 4 or not all(renders)
            or len(controls) != expected_controls or not all(controls)
            or [run["mode"] for run in renders] != ["cpu", "gpu", "gpu", "cpu"]):
        raise ValueError("missing instance render or control")
    # Invalid telemetry already prevents a summary. Keep that cell's audio
    # comparison out of diagnostic output too, even if all waveforms match.
    if any(run.get("telemetry", {}).get("telemetry_valid") is not True for run in (*renders, *controls)):
        raise ValueError("invalid telemetry for instance render or isolated control")
    cpu, gpu, gpu_repeat, cpu_repeat = renders
    for first, repeat in ((cpu, cpu_repeat), (gpu, gpu_repeat)):
        if len(set(first["sha256"])) != count:
            raise ValueError(f"{first['mode']} lane outputs not distinct")
        if first["sha256"] != repeat["sha256"]:
            raise ValueError(f"{first['mode']} lane A/A mismatch")
    lanes = []
    for i in range(count):
        control = controls[i] if controls else None
        if control and (control["mode"] != "cpu" or control["sha256"] != [cpu["sha256"][i]]):
            raise ValueError(f"CPU output differs from isolated lane {i + 1}")
        paths = Path(cpu["wav"][i]), Path(gpu["wav"][i])
        # Anchor the unscaled primary to calibrated impulse positions and
        # response bands. A shared CPU/GPU shift would pass the residual alone.
        result = (compare(*paths, rate, cpu["telemetry"], gpu["telemetry"]) if i == 0
                  else residual(*paths, rate))
        lanes.append(dict(lane=i + 1, isolated_cpu=control["name"] if control else None, **result))
    return lanes


def run(renderer, checker, model, output, instance_matrix=False):
    output.mkdir(mode=0o700, parents=True, exist_ok=True)
    summary = output / "summary.json"
    if summary.is_file() or summary.is_symlink():
        # Preserve earlier evidence without leaving a success at the public path.
        with tempfile.NamedTemporaryFile(dir=output, prefix="invalidated-", delete=False) as old:
            archive = old.name
        summary.replace(archive)
    if any(output.iterdir()):
        raise ValueError("use a fresh output directory for each run")
    private = output / "inputs"
    model_copy = private / "a1.nam"
    states = output / "states"
    seeds = {}
    identities, digests, runs, cases, errors = {}, {}, {}, {}, []
    report = dict(scope="headless-only", fixture="A1", instance_matrix_requested=instance_matrix,
                  sha256=digests, runs=runs, seeds=seeds, rates=cases, errors=errors)

    def record(path):
        snapshot = file_identity(path)
        if not snapshot["size"]:
            raise ValueError(f"missing, linked or empty evidence: {path}")
        identities[path] = snapshot
        digests[str(path)] = snapshot["sha256"]

    def snapshot(source, target):
        with target.open("xb") as stream:
            stream.write(source.read_bytes())
        target.chmod(0o400)
        record(target)
        if digests[str(source)] != digests[str(target)] or file_identity(source) != identities[source]:
            raise ValueError(f"input changed while copying {source}")

    def capture(name, command, outputs=(), bindings=()):
        log = output / f"{name}.log"
        argv = list(map(str, command))
        entry = runs[name] = dict(argv=argv, log=str(log), exit=None)
        if any(path.exists() or path.is_symlink() for path in outputs):
            raise ValueError(f"unexpected existing output for {name}")
        entry["identity_before"] = {str(path): file_identity(path) for path in bindings}
        if any(entry["identity_before"][str(path)] != identities[path] for path in bindings):
            raise ValueError(f"bound executable or input changed before {name}")
        try:
            environment = os.environ.copy()
            environment.pop("PULP_TRACE_PATH", None)
            with log.open("xb") as stream:
                entry["exit"] = subprocess.run(argv, stdout=stream, stderr=subprocess.STDOUT,
                                               timeout=40, env=environment).returncode
        finally:
            entry["identity_after"] = {str(path): file_identity(path) for path in bindings}
            for path in (log, *outputs):
                if path.is_file() and path.stat().st_size:
                    if path.is_symlink() or path.stat().st_nlink != 1:
                        raise ValueError(f"linked output for {name}: {path}")
                    if path.parent == states:
                        path.chmod(0o400)
                    record(path)
        if entry["identity_before"] != entry["identity_after"]:
            raise ValueError(f"bound executable or input changed during {name}")
        missing = [path.name for path in (log, *outputs) if str(path) not in digests]
        if entry["exit"] != 0 or missing:
            raise ValueError(f"{name} exited {entry['exit']}, missing evidence {missing}")
        return log.read_text()

    def check(name, operation, *args):
        try:
            return operation(*args)
        except (OSError, ValueError, subprocess.TimeoutExpired) as error:
            errors.append(f"{name}: {error}")
            return None

    def read_reports(name, log, rate, mode, timing, deadline, block=BLOCK, count=1):
        # The log is already bound and hashed. Preserve each lane even when
        # the original delivery checks fail or no waveform is publishable.
        original_log = log
        shadow_valid = True
        if mode == "gpu":
            log, snapshots = shadow_reports(log, count)
            runs[name]["shadow_snapshots"] = snapshots
            for snapshot in snapshots:
                if snapshot["mode"] != "worker" or any(snapshot[key] for key in
                        ("delivered", "late", "double_miss", "input_dropped", "resyncs")):
                    errors.append(f"{name}: unhealthy worker shadow: {snapshot}")
                    shadow_valid = False
        stats = parse_renderer_reports(log, rate, mode, count)
        settled = report.setdefault("diagnostics_settled", stats["diagnostics_settled"])
        if settled != stats["diagnostics_settled"]:
            raise ValueError("renderer switched diagnostic schemas during the run")
        # A bad lane must not suppress either independent check. Preserve
        # the real rows and the timing result even on a rejected trial.
        before = len(errors)
        check(name, parity["reject_dropouts"], original_log)
        check(name, validate_delivery_rows, stats)
        check(name, validate_primary_delivery, stats)
        stats["delivery_valid"] = len(errors) == before
        timing_result = check(name, validate_callback_timing, stats, timing, deadline, block)
        stats["timing_valid"] = timing_result is not None
        stats["telemetry_valid"] = stats["delivery_valid"] and stats["timing_valid"] and shadow_valid
        return stats

    def render(rate, mode, direct=False):
        name = f"seed-{mode}" if direct else f"{rate}-{mode}"
        source = output / f"{rate}-impulse.wav"
        audio = private / source.name
        wav, timing = output / f"{name}.wav", output / f"{name}.ns"
        deadline = output / f"{name}.deadline"
        saved = states / f"{name}.state"
        bindings = [renderer, model, model_copy, source, audio]
        positional_model = None
        flags = ["--reference-chain-delay", DELAY] if mode == "cpu" else ["--shadow-report", "on"]
        if direct:
            if rate != 48000:
                raise ValueError("direct seeds require 48000 Hz")
            if mode == "gpu":
                flags += ["--gpu", "on"]
        else:
            if mode not in seeds:
                raise ValueError(f"no validated {mode} seed")
            seed = Path(seeds[mode]["path"])
            bindings.append(seed)
            positional_model = private / f"{name}-positional-missing.nam"
            if positional_model.exists() or positional_model.is_symlink():
                raise ValueError(f"unexpected restore positional model: {positional_model}")
            flags += ["--restore-headless-state", seed]
        model_argument = model_copy if direct else positional_model
        log = capture(name, [renderer, model_argument, audio, wav, timing, "--block", BLOCK,
                             "--pace", "on", "--deadline-telemetry", deadline,
                             *flags, "--save-state", saved], (wav, timing, deadline, saved), bindings)
        if positional_model is not None and (positional_model.exists() or positional_model.is_symlink()):
            raise ValueError(f"restore created positional model: {positional_model}")
        state = dict(path=str(saved), sha256=digests[str(saved)])
        if direct:
            # Keep valid seeds for diagnosis even when a paced run is late.
            store_hash = validate_seed(saved.read_bytes(), mode, model_copy.read_bytes())
            seeds[mode] = dict(**state, rate=rate, store_sha256=store_hash,
                               model_sha256=digests[str(model_copy)])
        else:
            if state["sha256"] != seeds[mode]["sha256"] or saved.read_bytes() != seed.read_bytes():
                raise ValueError(f"{mode} returned state differs from seed")
            state["seed_sha256"] = seeds[mode]["sha256"]
        # Preserve waveform measurements even when delivery or deadlines fail.
        stats = read_reports(name, log, rate, mode, timing, deadline)
        stats["state"] = state
        return stats

    def trial(name, rate, block, mode, count, lane):
        source = output / f"{rate}-lane-{lane}.wav"
        audio = private / source.name
        waves = [output / f"{name}.wav"] + [output / f"{name}-lane-{i}.wav" for i in range(2, count + 1)]
        timing, deadline = output / f"{name}.ns", output / f"{name}.deadline"
        flags = (["--reference-chain-delay", DELAY] if mode == "cpu"
                 else ["--shadow-report", "on", "--gpu", "on"])
        if count > 1:
            flags.extend(["--lane-output-prefix", output / f"{name}-lane"])
        log = capture(name, [renderer, model_copy, audio, waves[0], timing, "--block", block,
                             "--pace", "on", "--instances", count, "--deadline-telemetry", deadline, *flags],
                      (*waves, timing, deadline), [renderer, model, model_copy, source, audio])
        stats = read_reports(name, log, rate, mode, timing, deadline, block, count)
        # Exact per-callback budgets remain in the bound deadline file.
        stats.pop("callback_budget_ns", None)
        return dict(name=name, mode=mode, telemetry=stats, wav=list(map(str, waves)),
                    sha256=[digests[str(path)] for path in waves])

    def matrix(rate, block):
        prefix = f"{rate}-{block}"
        cells = {}
        for count in (1, 4):
            controls = []
            if count == 4:
                controls.append(cells[1]["renders"][0])
                for lane in (2, 3, 4):
                    name = f"{prefix}-isolated-{lane}"
                    controls.append(check(name, trial, name, rate, block, "cpu", 1, lane))
            renders = []
            for i, mode in enumerate(("cpu", "gpu", "gpu", "cpu"), 1):
                name = f"{prefix}-{count}inst-{mode}-{i}"
                renders.append(check(name, trial, name, rate, block, mode, count, 1))
            evidence = check(f"{prefix}-{count}inst", compare_instances, rate, count, renders, controls)
            cells[count] = dict(renders=renders, isolated=controls, comparison=evidence)
        return cells

    def fallback():
        log = capture("three-stage", [checker, "--verify-gpu-host-rates", model_copy],
                      bindings=(checker, model, model_copy))
        return check_state(log)

    def pair(prefix, rate, case):
        cpu, gpu = output / f"{prefix}-cpu.wav", output / f"{prefix}-gpu.wav"
        case["comparison"] = check(prefix, compare, cpu, gpu, rate, case["cpu"], case["gpu"])

    try:
        for path in (renderer, checker, model, HERE, MATRIX, HERE.with_name("check-gpu-parity.py")):
            record(path)
        if model.suffix.lower() != ".nam" or digests[str(model)] != helpers["EXPECTED_A1_SHA256"]:
            raise ValueError("expected the pinned A1 .nam fixture")
        report["initial_identity"] = {str(path): identities[path] for path in (renderer, checker, model)}
        private.mkdir(mode=0o700)
        snapshot(model, model_copy)
        for rate in PDC:
            source = output / f"{rate}-impulse.wav"
            expected = impulse(source, rate)
            record(source)
            if digests[str(source)] != expected:
                raise ValueError(f"unexpected generated stimulus for {rate}")
            snapshot(source, private / source.name)
            cases[rate] = {"input": str(private / source.name), "frames": 2 * rate,
                           "input_sha256": digests[str(source)]}
            if instance_matrix:
                for lane in range(1, 5):
                    source = output / f"{rate}-lane-{lane}.wav"
                    expected = isolated_impulse(source, rate, lane)
                    record(source)
                    if digests[str(source)] != expected:
                        raise ValueError(f"unexpected generated matrix input at {rate} lane {lane}")
                    snapshot(source, private / source.name)
        private.chmod(0o500)
        input_dir_ctime = private.stat().st_ctime_ns
        states.mkdir(mode=0o700)
        report["three_stage_fallback"] = check("three-stage", fallback)
        direct = report["direct_48000"] = {}
        for mode in ("cpu", "gpu"):
            direct[mode] = check(f"seed-{mode}", render, 48000, mode, True)
        pair("seed", 48000, direct)
        if len(seeds) == 2 and seeds["cpu"]["store_sha256"] != seeds["gpu"]["store_sha256"]:
            raise ValueError("CPU and GPU seed controls differ")
        for rate, case in cases.items():
            for mode in ("cpu", "gpu"):
                case[mode] = check(f"{rate}-{mode}", render, rate, mode)
                if rate == 48000:
                    case[f"{mode}_vs_direct"] = check(
                        f"{mode} restore parity", residual, output / f"seed-{mode}.wav",
                        output / f"{rate}-{mode}.wav", rate)
            pair(str(rate), rate, case)
            if instance_matrix:
                case["instance_matrix"] = {block: matrix(rate, block) for block in (32, 64, 128)}
        if private.is_symlink() or private.stat().st_ctime_ns != input_dir_ctime:
            raise ValueError("private input directory changed during run")
        for name, identity in identities.items():
            if file_identity(name) != identity:
                raise ValueError(f"input or evidence changed during run: {name}")
    except (OSError, ValueError) as error:
        errors.append(str(error))
    report["status"] = "diagnostic-only" if errors else "qualified"
    pending = output / "report.tmp"
    with pending.open("x") as stream:
        stream.write(json.dumps(report, indent=2, allow_nan=False) + "\n")
    pending.replace(output / "diagnostic.json" if errors else summary)
    if errors:
        raise ValueError("\n".join(errors))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("renderer", "checker", "model", "output"):
        parser.add_argument(name, type=Path)
    parser.add_argument("--instance-matrix", action="store_true",
                        help="also run the 18 paced same-model cells with isolated CPU controls")
    args = parser.parse_args()
    try:
        run(args.renderer.absolute(), args.checker.absolute(), args.model.absolute(), args.output.absolute(),
            args.instance_matrix)
    except (OSError, ValueError) as error:
        parser.exit(1, f"{error}\n")
    print(f"Headless rates qualified: {args.output / 'summary.json'}")


if __name__ == "__main__":
    main()
