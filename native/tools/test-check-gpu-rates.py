"""Synthetic rate checks. No GPU, product executable or installed model required."""
import json
import math
import os
import runpy
import struct
import subprocess
import tempfile
import unittest
import wave
import zlib
from pathlib import Path
from unittest.mock import patch

rates = runpy.run_path(str(Path(__file__).with_name("check-gpu-rates.py")))
STATE = """48000 Hz: GPU request retained, 3 prepared GPU stages, PDC 1152
44100 Hz: GPU request retained, 3 prepared GPU stages, PDC 1087
88200 Hz: GPU request retained, 0 prepared GPU stages, PDC 42
96000 Hz: GPU request retained, 3 prepared GPU stages, PDC 2380
48000 Hz: GPU request retained, 3 prepared GPU stages, PDC 1152
"""
CPU = """scheduled_deadline_misses=0 max_callback_start_delay_ns=1 max_completion_lateness_ns=0
callback_overruns=0
host_rate=44100 total_latency_samples=29 gpu_stages=0 reference_chain_delay=384
"""
GPU = CPU.split("host_rate")[0] + """host_rate=44100 total_latency_samples=382 gpu_stages=1 reference_chain_delay=0
gpu_blocks=748 fallback_blocks=0 completed_blocks=749 recovery_reason=0 added_latency_samples=353
"""


def shadow_rows(count):
    return "".join(f"shadow index={i} stage=0 mode=worker inline_cost_total_pct=3.125 "
                   "delivered=0 late=0 double_miss=0 input_dropped=0 resyncs=0 "
                   "worker_interactive_qos=1 render_thread_qos=user_initiated\n" for i in range(count))


# Host controls in a real direct 48 kHz seed, independent of the validator.
CONTROLS = (
    (1368695258, 0.5), (3452570371, 0.5), (3572886496, 0.2), (2784553974, 1),
    (1189775548, 0.5), (2725861418, 0.1), (2906145586, 1), (826871130, 0.7),
    (3875328266, 0.5), (3501274088, 0.5), (606831207, 0.5), (3963902915, 1),
    (2093167243, 0), (1808038041, 0.8125), (1919790731, 0.25), (2316169968, 1),
    (828380740, 0.5), (1765218981, 1), (2284269741, 1), (2254188278, 0.5),
    (1682732260, 0), (3362729510, 0.5), (3727215423, 1), (3851596490, 1),
    (1722843577, 1 / 3), (2054950105, 1),
)


def seed_bytes(gpu, model=b"test model", control=None, params=CONTROLS, version=1):
    def with_crc(data):
        return data + struct.pack("<I", zlib.crc32(data))

    if control is not None:
        params = ((params[0][0], control),) + params[1:]
    store = with_crc(b"PULP" + struct.pack("<II", version, len(params))
                     + b"".join(struct.pack("<If", *item) for item in params))
    rig = (b"T3G1" if gpu else b"T3G0") + b"T3N1" + struct.pack("<II", 1, 2) + b"a1" + bytes(4)
    rig += b"T3R4" + struct.pack("<IB4fI", 1, 0, 0.5, 0.5, -1, 0, 1)
    rig += struct.pack("<I", len(model)) + model
    return with_crc(b"PLST" + struct.pack("<III", 1, len(store), len(rig)) + store + rig)


def telemetry(log, timing, deadline, rate, mode):
    stats = rates["renderer_reports"](log, rate, mode)
    return rates["validate_telemetry"](stats, timing, deadline)


def write_timings(timing, deadline, rate, block=128):
    rows = []
    for frame in range(0, 2 * rate, block):
        end = min(frame + block, 2 * rate)
        budget = int(end / rate * 1e9) - int(frame / rate * 1e9)
        rows.append(f"12000 1 {budget} {budget - 12001}\n")
    timing.write_text("12000\n" * len(rows))
    deadline.write_text("".join(rows))


# Absolute peaks from independent inspection, including the projected first
# 96 kHz peak for the new input at frame 9600. Synthetic bands have the
# reference energy, without embedding model audio in the test.
PEAKS = {44100: (4836, 22458, 44524), 48000: (5232, 24413, 48431), 96000: (10507, 48906, 96907)}
LATENCY = {44100: (29, 382), 48000: (0, 384), 96000: (76, 844)}


def reports(rate):
    cpu, gpu = LATENCY[rate]
    return (dict(total_latency_samples=cpu, reference_chain_delay=384),
            dict(total_latency_samples=gpu, reference_chain_delay=0))


def wav(path, rate=44100, frames=None, shift=0, scale=1.0, last=0.0, mid_tail=None,
        omit=(), no_decay=False):
    frames = 2 * rate if frames is None else frames
    data = bytearray(8 * frames)
    for index, (lag, amplitude, norms, sums) in enumerate(rates["RESPONSES"][rate]):
        if index in omit:
            continue
        frame = PEAKS[rate][index] + shift
        if not no_decay:
            edges = [frame + 1] + [frame + round(rate * ms / 1000) for ms in (5, 25, 50, 100, 250)]
            bands = [(frame - lag - 12, frame)] + list(zip(edges, edges[1:]))
            for (start, end), norm, total in zip(bands, norms, sums):
                # Alternate around the mean with a symmetric pair of
                # deviations, keeping both the signed sum and L2 norm.
                n = end - start
                mean = total / n
                delta = math.sqrt((norm**2 - n * mean**2) / (n - n % 2))
                for pos in range(start, end):
                    deviation = 0 if pos == end - 1 and n % 2 else delta if pos % 2 else -delta
                    value = (mean + deviation) * scale
                    struct.pack_into("<ff", data, pos * 8, value, value)
        struct.pack_into("<ff", data, 8 * frame, amplitude * scale, amplitude * scale)
    if mid_tail is not None:
        struct.pack_into("<ff", data, 8 * mid_tail, mid_tail and .2 or .0, mid_tail and .2 or .0)
    struct.pack_into("<ff", data, len(data) - 8, last, last)
    path.write_bytes(struct.pack("<4sI8sIHHIIHH4sI", b"RIFF", len(data) + 36, b"WAVEfmt ",
                                 16, 3, 2, rate, rate * 8, 8, 32, b"data", len(data)) + data)


class RateTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = Path(tmp.name)
        self.cpu, self.gpu, self.ns = root / "cpu.wav", root / "gpu.wav", root / "gpu.ns"
        self.output, self.model = root / "run", root / "a1.nam"
        self.model.write_bytes(b"test model")
        self.deadline = root / "gpu.deadline"
        write_timings(self.ns, self.deadline, 44100)

    def test_state_order_request_and_pdc(self):
        lines = STATE.splitlines(keepends=True)
        for index in range(len(lines)):
            with self.subTest(omitted=index), self.assertRaises(ValueError):
                rates["check_state"]("".join(lines[:index] + lines[index + 1:]))
        for bad in (STATE + STATE, STATE.replace("retained", "lost"),
                    STATE.replace("0 prepared", "3 prepared"), STATE.replace("1087", "1088"),
                    STATE.replace("PDC 42", "PDC 0"), STATE.replace("96000", "88200")):
            with self.subTest(log=bad), self.assertRaises(ValueError):
                rates["check_state"](bad)

    def test_complete_fallback_sequence_out_of_order(self):
        lines = STATE.splitlines(keepends=True)
        lines[1], lines[2] = lines[2], lines[1]
        with self.assertRaisesRegex(ValueError, "saved-state sequence"):
            rates["check_state"]("".join(lines))

    def test_exact_stereo_stimulus_at_every_rate(self):
        # Independent of stimulus() and the renderer. Compare all silent frames too.
        for rate, indices in ((44100, (4410, 22047, 44099)),
                              (48000, (4800, 23997, 47999)),
                              (96000, (9600, 47997, 95999))):
            with self.subTest(rate=rate):
                path = self.output.parent / f"{rate}-expected.wav"
                rates["impulse"](path, rate)
                expected = bytearray(2 * rate * 4)
                for frame, stereo in zip(indices, ((8000, 4000), (-10000, -5000), (11000, 5500))):
                    struct.pack_into("<hh", expected, 4 * frame, *stereo)
                with wave.open(str(path), "rb") as source:
                    self.assertEqual(source.getparams()[:5], (2, 2, rate, 2 * rate, "NONE"))
                    self.assertTrue(source.readframes(2 * rate) == expected, "unexpected stereo PCM16 stimulus")

    def test_incomplete_duplicate_or_unexpected_telemetry(self):
        for log, mode in ((GPU, "gpu"), (CPU, "cpu")):
            for line in log.splitlines(keepends=True):
                for bad in (log.replace(line, ""), log + line, log + "instances=1\n",
                            log.replace(line, "broken\n")):
                    with self.subTest(log=bad), self.assertRaises(ValueError):
                        telemetry(bad, self.ns, self.deadline, 44100, mode)
        with self.assertRaises(ValueError):
            telemetry(CPU + GPU.splitlines()[-1], self.ns, self.deadline, 44100, "cpu")

    def test_callback_gates_on_both_paths(self):
        for log, mode in ((GPU, "gpu"), (CPU, "cpu")):
            for key in ("scheduled_deadline_misses", "callback_overruns", "max_completion_lateness_ns"):
                with self.subTest(mode=mode, key=key), self.assertRaises(ValueError):
                    telemetry(log.replace(key + "=0", key + "=1"), self.ns, self.deadline, 44100, mode)

    def test_cxx_rounded_partial_deadline_budget(self):
        # render-model.cpp rounds both frameTime endpoints to nanoseconds.
        self.assertEqual(rates["callback_budget_ns"](88192, 8, 44100), 181406)
        self.assertEqual(rates["callback_budget_ns"](88064, 128, 44100), 2902495)

    def test_partial_last_block_and_bad_timings(self):
        for last in ("", "0\n", "nan\n", "-1\n", "181406\n", "1\n1\n"):
            self.ns.write_text("12000\n" * 689 + last)
            with self.subTest(last=last), self.assertRaises(ValueError):
                telemetry(GPU, self.ns, self.deadline, 44100, "gpu")

    def test_row_integrity_and_paced_release(self):
        rows = self.deadline.read_text().splitlines(keepends=True)
        self.assertEqual(rows[-1], "12000 1 181406 169405\n")
        for last in ("", rows[-1] * 2, "junk\n", "12000 1 181406\n",
                     "12001 1 181406 169404\n", "12000 1 181405 169404\n",
                     "12000 1 181406 169406\n", "12000 -1 181406 169407\n",
                     "12000 169407 181406 -1\n"):
            self.deadline.write_text("".join(rows[:-1]) + last)
            log = CPU.replace("delay_ns=1", "delay_ns=169407") if " -1\n" in last else CPU
            with self.subTest(last=last), self.assertRaises(ValueError):
                telemetry(log, self.ns, self.deadline, 44100, "cpu")

    def test_start_delay_is_bound_to_its_own_row(self):
        rows = self.deadline.read_text().splitlines(keepends=True)
        rows[0] = "12000 200000 2902494 2690494\n"
        rows[-1] = "12000 169406 181406 0\n"
        self.deadline.write_text("".join(rows))
        for log, mode in ((CPU, "cpu"), (GPU, "gpu")):
            with self.assertRaisesRegex(ValueError, "maximum"):
                telemetry(log, self.ns, self.deadline, 44100, mode)
            result = telemetry(log.replace("delay_ns=1", "delay_ns=200000"),
                                        self.ns, self.deadline, 44100, mode)
            self.assertEqual(result["minimum_callback_slack_ns"], 0)

    def test_rounded_budget_does_not_excuse_duration_overrun(self):
        rows = self.deadline.read_text().splitlines(keepends=True)
        durations = self.ns.read_text().splitlines(keepends=True)
        # A 128-frame callback lasts 2902494.33... ns, even where endpoints round up.
        durations[-2] = "2902495\n"
        rows[-2] = "2902495 0 2902495 0\n"
        self.ns.write_text("".join(durations))
        self.deadline.write_text("".join(rows))
        with self.assertRaisesRegex(ValueError, "late callback"):
            telemetry(GPU, self.ns, self.deadline, 44100, "gpu")

    def test_unsupported_rate(self):
        with self.assertRaisesRegex(ValueError, "unsupported"):
            telemetry(CPU, self.ns, self.deadline, 88200, "cpu")
        with self.assertRaisesRegex(ValueError, "unsupported"):
            rates["impulse"](self.cpu, 88200)
        self.assertFalse(self.cpu.exists())

    def test_delivery_and_pdc(self):
        for key, value in (("gpu_blocks", 0), ("gpu_blocks", 1), ("fallback_blocks", 1),
                           ("completed_blocks", 747), ("completed_blocks", 751),
                           ("recovery_reason", 1), ("added_latency_samples", 384),
                           ("host_rate", 48000), ("total_latency_samples", 381),
                           ("gpu_stages", 2), ("reference_chain_delay", 384)):
            bad = GPU.replace(key + "=" + GPU.split(key + "=")[1].split()[0], f"{key}={value}")
            with self.subTest(key=key, value=value), self.assertRaises(ValueError):
                telemetry(bad, self.ns, self.deadline, 44100, "gpu")
        for bad in (CPU.replace("384", "0"), CPU.replace("29", "0"), CPU.replace("stages=0", "stages=1")):
            with self.assertRaises(ValueError):
                telemetry(bad, self.ns, self.deadline, 44100, "cpu")

    def test_each_impulse_is_required_in_each_channel_at_every_rate(self):
        for rate, peaks in PEAKS.items():
            wav(self.cpu, rate)
            original = self.cpu.read_bytes()
            for index, peak in enumerate(peaks):
                for channel in (0, 1):
                    for value in (0, 0.1):
                        data = bytearray(original)
                        struct.pack_into("<f", data, 44 + peak * 8 + channel * 4, value)
                        self.cpu.write_bytes(data)
                        with self.subTest(rate=rate, index=index, channel=channel, value=value), \
                                self.assertRaisesRegex(ValueError, f"impulse {index+1} channel {channel+1}"):
                            rates["event"](self.cpu, rate, "cpu", reports(rate)[0])

    def test_whole_response_omissions_independently_fail(self):
        for rate in PEAKS:
            for index in range(3):
                wav(self.cpu, rate, omit=(index,))
                self.gpu.write_bytes(self.cpu.read_bytes())
                with self.subTest(rate=rate, index=index), self.assertRaisesRegex(ValueError, f"impulse {index+1}"):
                    rates["compare"](self.cpu, self.gpu, rate, *reports(rate))

    def test_96k_stimulus_and_missing_first_response(self):
        rates["impulse"](self.gpu, 96000)
        with wave.open(str(self.gpu), "rb") as source:
            source.setpos(9600)
            self.assertEqual(source.readframes(2), struct.pack("<hhhh", 8000, 4000, 0, 0))
        wav(self.cpu, 96000, omit=(0,))
        with self.cpu.open("r+b") as stream:
            stream.seek(44 + 9601 * 8)
            stream.write(struct.pack("<ff", -0.00006698, -0.00006698))
        self.gpu.write_bytes(self.cpu.read_bytes())
        with self.assertRaisesRegex(ValueError, "impulse 1"):
            rates["compare"](self.cpu, self.gpu, 96000, *reports(96000))

    def test_decay_ceiling_is_scoped_to_corrected_96k(self):
        lane = [0.0] * 30000
        lane[101] = 0.32
        with self.assertRaisesRegex(ValueError, "response exceeds envelope"):
            rates["response_bands"](lane, 0, 100, 48000, "48k")
        norms, sums, _ = rates["response_bands"](lane, 0, 100, 96000, "96k")
        self.assertEqual(len(norms), 6)
        self.assertEqual(len(sums), 6)

    def test_common_mode_spikes_and_missing_decay(self):
        for change in [dict(mid_tail=i) for i in (3000, 18000, 50000, 60000)] + [dict(no_decay=True)]:
            wav(self.cpu, **change)
            wav(self.gpu, **change)
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "energy|envelope|quiet|norm"):
                rates["compare"](self.cpu, self.gpu, 44100, *reports(44100))

    def test_common_mode_decay_inversion_preserves_energy_but_fails(self):
        wav(self.cpu)
        data = bytearray(self.cpu.read_bytes())
        for frame in range(44525, 44524 + round(44100 * 0.005)):
            for channel in (0, 1):
                data[44 + frame * 8 + channel * 4 + 3] ^= 0x80
        self.cpu.write_bytes(data)
        self.gpu.write_bytes(data)
        with self.assertRaisesRegex(ValueError, "signed sum"):
            rates["compare"](self.cpu, self.gpu, 44100, *reports(44100))

    def test_96k_shared_startup_spike_fails_its_calibrated_sum(self):
        wav(self.cpu, 96000)
        data = bytearray(self.cpu.read_bytes())
        offset = 44 + 12906 * 8
        left, right = struct.unpack_from("<ff", data, offset)
        struct.pack_into("<ff", data, offset, left + 0.095, right + 0.095)
        self.cpu.write_bytes(data)
        self.gpu.write_bytes(data)
        with self.assertRaisesRegex(ValueError, "signed sum"):
            rates["compare"](self.cpu, self.gpu, 96000, *reports(96000))

    def test_96k_final_gpu_impulse_uses_the_measured_band_limit(self):
        wav(self.cpu, 96000)
        # Spread the measured signed change across 16 stereo frames, well
        # within the per-sample residual limit. Test both sides of the gate.
        def vary(impulse, change):
            data = bytearray(self.cpu.read_bytes())
            first = PEAKS[96000][impulse] + 480
            for frame in range(first, first + 16):
                offset = 44 + 8 * frame
                left, right = struct.unpack_from("<ff", data, offset)
                struct.pack_into("<ff", data, offset, left + change / 16, right + change / 16)
            self.gpu.write_bytes(data)

        vary(2, -0.000039)
        rates["compare"](self.cpu, self.gpu, 96000, *reports(96000))
        with self.assertRaisesRegex(ValueError, "signed sum mismatch in band 2"):
            rates["event"](self.gpu, 96000, "cpu", reports(96000)[0])
        for impulse, change in ((0, -0.000039), (1, -0.000039), (2, -0.000060), (2, 0.000060)):
            vary(impulse, change)
            with self.subTest(impulse=impulse, change=change), \
                    self.assertRaisesRegex(ValueError, "signed sum mismatch in band 2"):
                rates["compare"](self.cpu, self.gpu, 96000, *reports(96000))

    def test_96k_shared_decay_inversion_fails_its_calibrated_sum(self):
        wav(self.cpu, 96000)
        data = bytearray(self.cpu.read_bytes())
        start = PEAKS[96000][0] + round(96000 * 0.100)
        stop = PEAKS[96000][0] + round(96000 * 0.250)
        for frame in range(start, stop):
            for channel in (0, 1):
                data[44 + frame * 8 + channel * 4 + 3] ^= 0x80
        self.cpu.write_bytes(data)
        self.gpu.write_bytes(data)
        with self.assertRaisesRegex(ValueError, "signed sum"):
            rates["compare"](self.cpu, self.gpu, 96000, *reports(96000))

    def test_expected_latency_rejects_equal_cpu_gpu_shift(self):
        for rate in PEAKS:
            for shift in (-1, 1):
                wav(self.cpu, rate, shift=shift)
                wav(self.gpu, rate, shift=shift)
                with self.subTest(rate=rate, shift=shift), self.assertRaisesRegex(ValueError, "position"):
                    rates["compare"](self.cpu, self.gpu, rate, *reports(rate))

    def test_report_and_waveform_are_independent(self):
        for rate in PEAKS:
            for mode, stats in zip(("cpu", "gpu"), reports(rate)):
                wav(self.cpu, rate)
                for key in stats:
                    with self.subTest(rate=rate, mode=mode, key=key), self.assertRaisesRegex(ValueError, "PDC"):
                        rates["event"](self.cpu, rate, mode, dict(stats, **{key: stats[key] + 1}))
                wav(self.cpu, rate, shift=1)
                with self.assertRaisesRegex(ValueError, "position"):
                    rates["event"](self.cpu, rate, mode, stats)

    def test_matching_wrong_rate_length_or_vacuous_event(self):
        for change in (dict(rate=48000), dict(frames=88199), dict(frames=88201),
                       dict(shift=-500), dict(scale=0.00001), dict(scale=0), dict(last=0.2)):
            wav(self.cpu, **change)
            wav(self.gpu, **change)
            with self.subTest(change=change), self.assertRaises(ValueError):
                rates["compare"](self.cpu, self.gpu, 44100, *reports(44100))

    def test_full_tail_residual_in_either_channel(self):
        wav(self.cpu)
        for frame in (44525, 50000, 88199):
            for channel in (0, 1):
                data = bytearray(self.cpu.read_bytes())
                offset = 44 + frame * 8 + channel * 4
                initial, = struct.unpack_from("<f", data, offset)
                struct.pack_into("<f", data, offset, initial + 0.000019)
                self.gpu.write_bytes(data)
                with self.subTest(frame=frame, channel=channel), self.assertRaisesRegex(ValueError, "residual"):
                    rates["compare"](self.cpu, self.gpu, 44100, *reports(44100))

    def test_last_right_sample_and_shift(self):
        wav(self.cpu)
        for change in (dict(last=0.00002), dict(last=float("nan")), dict(shift=1)):
            wav(self.gpu, **change)
            with self.subTest(change=change), self.assertRaises(ValueError):
                rates["compare"](self.cpu, self.gpu, 44100, *reports(44100))

    def test_peak_moves_within_residual_tolerance(self):
        # The correct sample remains untouched. A larger neighbour must win.
        for path in (self.cpu, self.gpu):
            wav(path)
            with path.open("r+b") as stream:
                stream.seek(44 + (4836 + 1) * 8)
                stream.write(struct.pack("<ff", -0.294786, -0.294786))
        with self.assertRaisesRegex(ValueError, "position"):
            rates["compare"](self.cpu, self.gpu, 44100, *reports(44100))

    def fake(self, argv, stdout, **kwargs):
        self.assertNotIn("PULP_TRACE_PATH", kwargs["env"])
        if "--verify-gpu-host-rates" in argv:
            self.assertEqual(Path(argv[2]).read_bytes(), b"test model")
            self.assertNotEqual(Path(argv[2]), self.model)
            stdout.write(STATE.encode())
        else:
            with wave.open(argv[2], "rb") as source:
                rate = source.getframerate()
                self.assertEqual(source.getnframes(), 2 * rate)
                source.setpos(rate - 1)
                self.assertEqual(source.readframes(rate + 1), struct.pack("<hh", 11000, 5500) + bytes(rate * 4))
            if "--restore-headless-state" in argv:
                self.assertFalse(Path(argv[1]).exists())
            else:
                self.assertEqual(Path(argv[1]).read_bytes(), b"test model")
            self.assertEqual(argv[5:9], ["--block", "128", "--pace", "on"])
            self.assertEqual(argv[9], "--deadline-telemetry")
            self.assertEqual(argv[-2], "--save-state")
            saved = Path(argv[-1])
            if "--restore-headless-state" in argv:
                self.assertNotIn("--gpu", argv)
                self.assertEqual(argv[-4], "--restore-headless-state")
                seed = Path(argv[-3])
                self.assertNotEqual(saved, seed)
                self.assertEqual(seed.stat().st_mode & 0o777, 0o400)
                state = seed.read_bytes()
                gpu = state == seed_bytes(True)
                self.assertEqual(state, seed_bytes(gpu))
                self.assertEqual(argv[11:-4], ["--shadow-report", "on"] if gpu else ["--reference-chain-delay", "384"])
            else:
                self.assertEqual(rate, 48000)
                gpu = "--gpu" in argv
                self.assertEqual(argv[11:-2], ["--shadow-report", "on", "--gpu", "on"]
                                 if gpu else ["--reference-chain-delay", "384"])
                state = seed_bytes(gpu)
            saved.write_bytes(state)
            baseline, added = {44100: (29, 353), 48000: (0, 384), 96000: (76, 768)}[rate]
            wav(Path(argv[3]), rate, 2 * rate)
            write_timings(Path(argv[4]), Path(argv[10]), rate)
            log = (GPU if gpu else CPU).replace("44100", str(rate)).replace("=29 ", f"={baseline} ")
            if gpu:
                log += shadow_rows(1)
            stdout.write(log.replace("=382 ", f"={baseline + added} ").replace("=353", f"={added}").encode())
        return subprocess.CompletedProcess(argv, 0)

    def exercise(self, fake, instance_matrix=False):
        with patch.dict(rates["helpers"], EXPECTED_A1_SHA256=rates["sha256"](self.model)), \
                patch("subprocess.run", side_effect=fake):
            rates["run"](self.ns, Path(__file__), self.model, self.output, instance_matrix)

    def test_paced_settled_renderer_order_and_telemetry(self):
        # Literal rows in render-model's paced emission order. Keep this fixture
        # independent of the legacy log strings and of the parser's field list.
        cpu = """scheduled_deadline_misses=0 max_callback_start_delay_ns=1 max_completion_lateness_ns=0
callback_overruns=0
diagnostics_settled=1
host_rate=44100 total_latency_samples=29 gpu_stages=0 reference_chain_delay=384
"""
        gpu = """scheduled_deadline_misses=0 max_callback_start_delay_ns=1 max_completion_lateness_ns=0
callback_overruns=0
diagnostics_settled=1
host_rate=44100 total_latency_samples=382 gpu_stages=1 reference_chain_delay=0
gpu_blocks=748 fallback_blocks=0 completed_blocks=750 recovery_reason=0 added_latency_samples=353
transport missed_blocks=0 worker_output_blocks=0 silence_blocks=0 priming_blocks=2 invalid_blocks=0 shadow_delivered_blocks=0 shadow_late_blocks=0 shadow_double_miss_blocks=0
"""
        for log, mode in ((cpu, "cpu"), (gpu, "gpu")):
            stats = telemetry(log, self.ns, self.deadline, 44100, mode)
            self.assertTrue(stats["diagnostics_settled"])
            self.assertEqual(stats["callback_count"], 690)
            self.assertEqual(stats["callback_overruns"], 0)
            rows = log.splitlines()
            for index in range(len(rows) - 1):
                swapped = rows.copy()
                swapped[index:index + 2] = swapped[index:index + 2][::-1]
                with self.subTest(mode=mode, swap=index), self.assertRaises(ValueError):
                    telemetry("\n".join(swapped), self.ns, self.deadline, 44100, mode)

    def test_instance_reports_reject_incomplete_settled_and_secondary_rows(self):
        transport = ("transport missed_blocks=0 worker_output_blocks=0 silence_blocks=0 priming_blocks=2 "
                     "invalid_blocks=0 shadow_delivered_blocks=0 shadow_late_blocks=0 shadow_double_miss_blocks=0\n")
        settled = GPU.replace("host_rate=", "diagnostics_settled=1\nhost_rate=") + transport
        suffix = "".join(f"instance_gpu index={i} stages=1 blocks=748 fallback=0\n" for i in range(4))
        suffix += "instances=4 gpu_instances=4 total_gpu_blocks=2992 total_fallback_blocks=0 callback_overruns=0\n"
        parse = rates["renderer_reports"]
        self.assertTrue(parse(settled + suffix, 44100, "gpu", 4)["diagnostics_settled"])
        self.assertFalse(parse(GPU + suffix, 44100, "gpu", 4)["diagnostics_settled"])
        for bad in (settled + transport, settled.replace(transport, ""), GPU + transport,
                    settled.replace("settled=1", "settled=0"), settled.replace("priming_blocks=2", "priming_blocks=1"),
                    settled.replace("double_miss_blocks=0", "double_miss_blocks=1")):
            with self.subTest(detail=bad), self.assertRaises(ValueError):
                parse(bad + suffix, 44100, "gpu", 4)
        for bad in (suffix.replace("index=1", "index=2"), suffix[:-4],
                    suffix.replace("blocks=748", "blocks=747", 1), suffix.replace("2992", "2991"),
                    suffix.replace("fallback=0", "fallback=1"), suffix + suffix):
            with self.subTest(detail=bad), self.assertRaises(ValueError):
                parse(settled + bad, 44100, "gpu", 4)

    def test_protected_audio_disqualifies_any_lane_including_with_valid_gpu_totals(self):
        reject = rates["parity"]["reject_dropouts"]
        reject(GPU + shadow_rows(1))
        for row in ("dropout_blocks=1 protected_cpu_blocks=0", "shadow_double_miss_blocks=1",
                    "shadow index=2 double_miss=1", "instance_gpu index=3 protected_cpu_blocks=2",
                    "total_dropout_blocks=1 total_protected_cpu_blocks=3"):
            log = GPU + row + "\n"
            with self.subTest(row=row), self.assertRaisesRegex(ValueError, "GPU dropout"):
                reject(log)
            with self.subTest(row=row), self.assertRaisesRegex(ValueError, "GPU dropout"):
                rates["renderer_reports"](log, 44100, "gpu")

    def test_instance_overruns_are_timing_failures_and_must_agree(self):
        for mode, log, gpu in (("cpu", CPU, 0), ("gpu", GPU, 1)):
            with self.subTest(mode=mode):
                prefix = log.replace("callback_overruns=0", "callback_overruns=12")
                prefix += "".join(f"instance_gpu index={i} stages={gpu} blocks={748 * gpu} fallback=0\n"
                                  for i in range(4))
                prefix += (f"instances=4 gpu_instances={4 * gpu} total_gpu_blocks={2992 * gpu} "
                           "total_fallback_blocks=0 callback_overruns=")
                stats = rates["renderer_reports"](prefix + "12", 44100, mode, 4)
                self.assertEqual(stats["callback_overruns"], 12)
                with self.assertRaisesRegex(ValueError, "late callback"):
                    rates["validate_telemetry"](stats, self.ns, self.deadline)
                for bad in ("0", "1", "012", "12 extra"):
                    with self.subTest(aggregate=bad), self.assertRaises(ValueError):
                        rates["renderer_reports"](prefix + bad, 44100, mode, 4)

    def simulate_instance(self, argv, stdout, **kwargs):
        if "--instances" not in argv:
            return self.fake(argv, stdout, **kwargs)
        self.assertNotIn("PULP_TRACE_PATH", kwargs["env"])
        audio = Path(argv[2])
        rate, _, lane = audio.stem.split("-")
        rate, lane = int(rate), int(lane)
        block = int(argv[argv.index("--block") + 1])
        count = int(argv[argv.index("--instances") + 1])
        self.assertEqual(argv[argv.index("--pace") + 1], "on")
        self.assertEqual(audio.parent, self.output / "inputs")
        gpu = int("--gpu" in argv)
        self.assertEqual(Path(argv[1]).read_bytes(), b"test model")
        self.assertEqual(argv[-2:] if count == 1 else argv[-4:-2],
                         ["--gpu", "on"] if gpu else ["--reference-chain-delay", "384"])
        gain = (1, .875, .75, .625)[lane - 1]
        self.assertEqual(struct.unpack_from("<ff", audio.read_bytes(), 44 + 8 * (rate - 1)),
                         (11000 * gain / 32768, 5500 * gain / 32768))
        wav(Path(argv[3]), rate, scale=gain)
        write_timings(Path(argv[4]), Path(argv[argv.index("--deadline-telemetry") + 1]), rate, block)
        cpu, delayed = LATENCY[rate]
        log = (GPU if gpu else CPU).replace("44100", str(rate)).replace("=29 ", f"={cpu} ")
        log = log.replace("=382 ", f"={delayed} ").replace("=353", f"={delayed - cpu}")
        if gpu:
            self.assertEqual(argv[argv.index("--shadow-report") + 1], "on")
            log += shadow_rows(count)
        if count == 4:
            self.assertEqual(lane, 1)
            prefix = argv[argv.index("--lane-output-prefix") + 1]
            for i, gain in enumerate((.875, .75, .625), 2):
                wav(Path(f"{prefix}-{i}.wav"), rate, scale=gain)
            log += "".join(f"instance_gpu index={i} stages={gpu} blocks={748 * gpu} fallback=0\n"
                           for i in range(4))
            log += (f"instances=4 gpu_instances={4 * gpu} total_gpu_blocks={2992 * gpu} "
                    "total_fallback_blocks=0 callback_overruns=0\n")
        stdout.write(log.encode())
        return subprocess.CompletedProcess(argv, 0)

    def test_shadow_snapshots_require_exact_stage_order_and_cost(self):
        parse = rates["shadow_reports"]
        four = shadow_rows(4)
        suffix = "instance\n" * 5
        remainder, snapshots = parse(GPU + four + suffix, 4)
        self.assertEqual(remainder.splitlines(), (GPU + suffix).splitlines())
        self.assertEqual([s["index"] for s in snapshots], list(range(4)))
        self.assertEqual(snapshots[-1]["inline_cost_total_pct"], 3.125)
        for before, after in (("index=2", "index=0"), ("stage=0", "stage=1"),
                              ("mode=worker", "mode=unknown"), ("3.125", "-1"),
                              ("3.125", "nan"), ("3.125", "1e999"), (" late=0", "")):
            with self.subTest(change=after), self.assertRaises(ValueError):
                parse(GPU + four.replace(before, after) + suffix, 4)
        for bad in ("", shadow_rows(3)):
            with self.assertRaises(ValueError):
                parse(GPU + bad + suffix, 4)

    def test_shadow_report_names_the_transport_worker(self):
        parse = rates["shadow_reports"]
        _, rows = parse(GPU + shadow_rows(1), 1)
        self.assertIsNone(rows[0]["transport_worker"])
        for name in ("realtime", "sdk_fallback", "none", "unavailable"):
            _, rows = parse(GPU + shadow_rows(1).replace(" render_", f" transport_worker={name} render_"), 1)
            self.assertEqual(rows[0]["transport_worker"], name)
        for bad in ("transport_worker=other ", "transport_worker= ", "worker=realtime "):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                parse(GPU + shadow_rows(1).replace(" render_", f" {bad}render_"), 1)

    def test_shadow_qos_preserves_worker_variation_and_unknown_priority(self):
        parse = rates["shadow_reports"]
        suffix = "instance\n" * 5
        four = shadow_rows(4).replace("worker_interactive_qos=1", "worker_interactive_qos=0", 1)
        _, rows = parse(GPU + four + suffix, 4)
        self.assertEqual([r["worker_interactive_qos"] for r in rows], [False, True, True, True])
        self.assertEqual([r["render_thread_qos"] for r in rows], ["user_initiated"] * 4)
        for name in ("user_interactive", "default", "utility", "background",
                     "unspecified", "unknown", "unavailable"):
            line = shadow_rows(1).replace("user_initiated", name).replace(
                "worker_interactive_qos=1", "worker_interactive_qos=unavailable")
            _, rows = parse(GPU + line, 1)
            self.assertIsNone(rows[0]["worker_interactive_qos"])
            self.assertEqual(rows[0]["render_thread_qos"], name)
        for before, after in (("worker_interactive_qos=0 ", ""),
                              ("worker_interactive_qos=0", "worker_interactive_qos=2"),
                              ("render_thread_qos=user_initiated", ""), ("user_initiated", "high"),
                              ("user_initiated", "utility")):
            with self.subTest(change=(before, after)), self.assertRaises(ValueError):
                parse(GPU + four.replace(before, after, 1) + suffix, 4)

    def test_unhealthy_shadows_preserve_independent_delivery_and_timing_failures(self):
        # Exercise each counter and each alternative policy in a separate trial.
        changes = {
            "44100-32-1inst-gpu-2": ("double_miss=0", "double_miss=1"),
            "44100-32-1inst-gpu-3": ("input_dropped=0", "input_dropped=1"),
            "48000-64-4inst-gpu-2": ("delivered=0", "delivered=1"),
            "48000-64-4inst-gpu-3": ("late=0", "late=1"),
            "96000-32-4inst-gpu-2": ("mode=worker", "mode=none"),
            "96000-32-4inst-gpu-3": ("resyncs=0", "resyncs=1"),
            "96000-128-1inst-gpu-3": ("mode=worker", "mode=inline"),
        }

        def bad_shadow(argv, stdout, **kwargs):
            result = self.simulate_instance(argv, stdout, **kwargs)
            if "--instances" not in argv:
                return result
            name = Path(argv[3]).stem
            if name in changes:
                log = Path(stdout.name)
                stdout.flush()
                rows = log.read_text().splitlines(keepends=True)
                index = max(i for i, row in enumerate(rows) if row.startswith("shadow "))
                rows[index] = rows[index].replace(*changes[name])
                if name == "44100-32-1inst-gpu-2":
                    rows[3] = rows[3].replace("fallback_blocks=0", "fallback_blocks=1")
                if name == "44100-32-1inst-gpu-3":
                    deadline = Path(argv[argv.index("--deadline-telemetry") + 1])
                    times = deadline.read_text().splitlines(keepends=True)
                    budget = int(times[0].split()[2])
                    times[0] = f"12000 {budget} {budget} -12000\n"
                    deadline.write_text("".join(times))
                log.write_text("".join(rows))
            return result

        with self.assertRaisesRegex(ValueError, "unhealthy worker shadow"):
            self.exercise(bad_shadow, instance_matrix=True)
        self.assertFalse((self.output / "summary.json").exists())
        report = json.loads((self.output / "diagnostic.json").read_text())
        self.assertEqual(report["status"], "diagnostic-only")
        self.assertTrue(any(e.startswith("44100-32-1inst-gpu-2: invalid GPU delivery")
                            for e in report["errors"]))
        self.assertIn("44100-32-1inst-gpu-3: late callback at block 0", report["errors"])
        for name, (_, change) in changes.items():
            with self.subTest(run=name):
                self.assertTrue(any(e.startswith(f"{name}: unhealthy worker shadow:")
                                    for e in report["errors"]))
                rate, block, count, _, attempt = name.split("-")
                cell = report["rates"][rate]["instance_matrix"][block][count[0]]
                self.assertIsNone(cell["comparison"])
                run = cell["renders"][int(attempt) - 1]
                self.assertFalse(run["telemetry"]["telemetry_valid"])
                snapshots = report["runs"][name]["shadow_snapshots"]
                self.assertEqual(len(snapshots), int(count[0]))
                key, value = change.split("=")
                self.assertEqual(str(snapshots[-1][key]), value)

    def test_protection_rows_keep_actual_counters_and_independent_deadlines(self):
        primary = "44100-32-1inst-gpu-2"
        secondary = "48000-64-4inst-gpu-3"
        aggregate = "96000-128-4inst-gpu-2"

        def tripped(argv, stdout, **kwargs):
            result = self.simulate_instance(argv, stdout, **kwargs)
            if "--instances" not in argv:
                return result
            name = Path(argv[3]).stem
            if name not in (primary, secondary, aggregate):
                return result
            stdout.flush()
            path = Path(stdout.name)
            text = path.read_text()
            if name == primary:
                text = text.replace("gpu_blocks=748 fallback_blocks=0", "gpu_blocks=17 fallback_blocks=1")
                text = text.replace("added_latency_samples=353",
                                    "added_latency_samples=353 dropout_blocks=1 protected_cpu_blocks=730")
            else:
                if name == secondary:
                    text = text.replace("index=2 stages=1 blocks=748 fallback=0",
                                        "index=2 stages=1 blocks=23 fallback=2 "
                                        "dropout_blocks=1 protected_cpu_blocks=722")
                    text = text.replace("gpu_instances=4 total_gpu_blocks=2992 total_fallback_blocks=0",
                                        "gpu_instances=3 total_gpu_blocks=2267 total_fallback_blocks=2")
                text = text.rstrip("\n") + " total_dropout_blocks=1 total_protected_cpu_blocks=722\n"
            if name != aggregate:
                deadline = Path(argv[argv.index("--deadline-telemetry") + 1])
                rows = deadline.read_text().splitlines(keepends=True)
                budget = int(rows[0].split()[2])
                rows[0] = f"12000 {budget} {budget} -12000\n"
                deadline.write_text("".join(rows))
            path.write_text(text)
            return result

        with self.assertRaisesRegex(ValueError, "GPU dropout"):
            self.exercise(tripped, instance_matrix=True)
        self.assertFalse((self.output / "summary.json").exists())
        report = json.loads((self.output / "diagnostic.json").read_text())
        for name in (primary, secondary, aggregate):
            with self.subTest(name=name):
                rate, block, count, _, attempt = name.split("-")
                cell = report["rates"][rate]["instance_matrix"][block][count[0]]
                self.assertIsNone(cell["comparison"])
                stats = cell["renders"][int(attempt) - 1]["telemetry"]
                self.assertFalse(stats["telemetry_valid"])
                self.assertFalse(stats["delivery_valid"])
                self.assertEqual(stats["timing_valid"], name == aggregate)
                self.assertTrue(any(e.startswith(f"{name}: invalid GPU delivery") for e in report["errors"]))
                if name != aggregate:
                    self.assertIn(f"{name}: late callback at block 0", report["errors"])
                if name == primary:
                    self.assertEqual((stats["gpu_blocks"], stats["dropout_blocks"],
                                      stats["protected_cpu_blocks"]), (17, 1, 730))
                else:
                    self.assertEqual(stats["aggregate_delivery"]["total_protected_cpu_blocks"], 722)
                    if name == secondary:
                        self.assertEqual(stats["instance_delivery"][2], dict(
                            index=2, stages=1, blocks=23, fallback=2, dropout_blocks=1, protected_cpu_blocks=722))
                        self.assertEqual(stats["aggregate_delivery"]["total_gpu_blocks"], 2267)
                    else:
                        self.assertGreater(stats["callback_count"], 0)

    def test_protection_pair_is_strict_even_for_diagnostics(self):
        for suffix in ("dropout_blocks=1", "protected_cpu_blocks=2", "dropout_blocks=0 protected_cpu_blocks=2 extra=1",
                       "dropout_blocks=1 dropout_blocks=1 protected_cpu_blocks=2", "dropout_blocks=-1 protected_cpu_blocks=0"):
            with self.subTest(suffix=suffix), self.assertRaises(ValueError):
                rates["parse_renderer_reports"](GPU.rstrip() + " " + suffix, 44100, "gpu", 1)

    def test_matrix_all_18_cells_and_bound_isolated_controls(self):
        self.exercise(self.simulate_instance, instance_matrix=True)
        report = json.loads((self.output / "summary.json").read_text())
        self.assertTrue(report["instance_matrix_requested"])
        self.assertFalse(report["diagnostics_settled"])
        self.assertEqual(report["fixture"], "A1")
        self.assertEqual(len(report["runs"]), 9 + 9 * (8 + 3))
        for rate in (44100, 48000, 96000):
            matrix = report["rates"][str(rate)]["instance_matrix"]
            self.assertEqual(set(matrix), {"32", "64", "128"})
            for size, cells in matrix.items():
                self.assertEqual(set(cells), {"1", "4"})
                for count, cell in cells.items():
                    runs = cell["renders"]
                    self.assertEqual([run["mode"] for run in runs], ["cpu", "gpu", "gpu", "cpu"])
                    self.assertEqual(len(cell["comparison"]), int(count))
                    self.assertEqual(len(cell["isolated"]), 4 if count == "4" else 0)
                    for run in runs + cell["isolated"]:
                        telemetry = run["telemetry"]
                        self.assertEqual(telemetry["callback_count"], math.ceil(2 * rate / int(size)))
                        self.assertEqual(telemetry["callback_p95_ns"], 12000)
                        self.assertTrue(telemetry["telemetry_valid"])
                        self.assertEqual([report["sha256"][name] for name in run["wav"]], run["sha256"])

    def test_failed_trials_do_not_hide_other_cells_or_publish_a_summary(self):
        def fail(argv, stdout, **kwargs):
            outcome = self.simulate_instance(argv, stdout, **kwargs)
            if "--instances" not in argv:
                return outcome
            name = Path(argv[3]).stem
            if name == "44100-32-isolated-2":
                stdout.seek(0)
                stdout.truncate()
                stdout.write(CPU.replace("host_rate=", "diagnostics_settled=1\nhost_rate=").encode())
            if name == "44100-32-4inst-gpu-3":
                timing = Path(argv[4])
                timing.write_text(timing.read_text().replace("12000", "0", 1))
            if name == "48000-64-4inst-gpu-2":
                (self.output / f"{name}-lane-4.wav").unlink()
            if name == "96000-128-4inst-cpu-4":
                with (self.output / f"{name}-lane-4.wav").open("ab") as stream:
                    stream.write(b"x")
            return outcome

        with self.assertRaisesRegex(ValueError, "inconsistent callback deadline"):
            self.exercise(fail, instance_matrix=True)
        self.assertFalse((self.output / "summary.json").exists())
        report = json.loads((self.output / "diagnostic.json").read_text())
        self.assertEqual(report["status"], "diagnostic-only")
        self.assertEqual(len(report["runs"]), 108)
        self.assertIn("renderer switched diagnostic schemas", str(report["errors"]))
        self.assertIn("48000-64-4inst-gpu-2-lane-4.wav", str(report["errors"]))
        self.assertIn("96000-128-4inst: cpu lane A/A mismatch", str(report["errors"]))

    def test_only_bad_timing_with_matching_audio_is_diagnostic(self):
        def bad_timing(argv, stdout, **kwargs):
            outcome = self.simulate_instance(argv, stdout, **kwargs)
            if "--instances" in argv and Path(argv[3]).stem == "96000-64-4inst-gpu-3":
                timing = Path(argv[4])
                timing.write_text(timing.read_text().replace("12000", "0", 1))
            return outcome

        with self.assertRaisesRegex(ValueError, "inconsistent callback deadline"):
            self.exercise(bad_timing, instance_matrix=True)
        self.assertFalse((self.output / "summary.json").exists())
        report = json.loads((self.output / "diagnostic.json").read_text())
        self.assertEqual(report["status"], "diagnostic-only")
        cell = report["rates"]["96000"]["instance_matrix"]["64"]["4"]
        self.assertEqual(cell["renders"][1]["sha256"], cell["renders"][2]["sha256"])
        self.assertFalse(cell["renders"][2]["telemetry"]["telemetry_valid"])
        self.assertIsNone(cell["comparison"])

    def test_telemetry_required_for_every_trial_and_isolated_control(self):
        runs = [dict(mode=mode, telemetry={"telemetry_valid": True})
                for mode in ("cpu", "gpu", "gpu", "cpu")]
        controls = [dict(mode="cpu", telemetry={"telemetry_valid": True}) for _ in range(4)]
        for index, trial in enumerate(runs + controls):
            for bad in ({}, {"telemetry_valid": False}, {"telemetry_valid": 1}):
                with self.subTest(index=index, bad=bad), self.assertRaisesRegex(ValueError, "invalid telemetry"):
                    with patch.dict(trial, telemetry=bad):
                        rates["compare_instances"](44100, 4, runs, controls)

    def test_isolated_controls_catch_consistent_swaps_and_shared_corruption(self):
        paths = [self.cpu.parent / f"lane-{i}.wav" for i in range(4)]
        for index, path in enumerate(paths):
            wav(path, scale=1 - index / 8)
        hashes = list(map(rates["sha256"], paths))
        controls = [dict(name=str(i), mode="cpu", sha256=[h], telemetry={"telemetry_valid": True})
                    for i, h in enumerate(hashes)]
        runs = [dict(mode=mode, wav=list(paths), sha256=list(hashes),
                     telemetry=dict(reports(44100)[mode == "gpu"], telemetry_valid=True))
                for mode in ("cpu", "gpu", "gpu", "cpu")]
        compare = rates["compare_instances"]
        for run in runs:
            for field in ("wav", "sha256"):
                run[field][1], run[field][2] = run[field][2], run[field][1]
        with self.assertRaisesRegex(ValueError, "isolated lane 2"):
            compare(44100, 4, runs, controls)
        runs[2]["sha256"][-1] = "wrong repeat"
        with self.assertRaisesRegex(ValueError, "gpu lane A/A"):
            compare(44100, 4, runs, controls)
        with self.assertRaisesRegex(ValueError, "missing"):
            compare(44100, 4, runs, controls[:-1])
        wav(self.cpu, shift=1)
        for run in runs:
            run.update(wav=[self.cpu], sha256=[rates["sha256"](self.cpu)])
        with self.assertRaisesRegex(ValueError, "position"):
            compare(44100, 1, runs, [])

    def test_complete_evidence(self):
        self.exercise(self.fake)
        summary = json.loads((self.output / "summary.json").read_text())
        self.assertEqual(summary["status"], "qualified")
        self.assertEqual(len(summary["runs"]), 9)
        self.assertEqual(set(summary["rates"]), {"44100", "48000", "96000"})
        self.assertEqual(summary["initial_identity"][str(self.ns)]["sha256"], rates["sha256"](self.ns))
        self.assertEqual(summary["three_stage_fallback"], STATE.splitlines())
        self.assertEqual(summary["direct_48000"]["comparison"]["compared_frames"], 96000)
        for mode in ("cpu", "gpu"):
            seed = summary["seeds"][mode]
            self.assertEqual(Path(seed["path"]).read_bytes(), seed_bytes(mode == "gpu"))
            self.assertEqual(seed["model_sha256"], rates["sha256"](self.model))
            self.assertEqual(summary["rates"]["48000"][f"{mode}_vs_direct"]["peak_residual"], 0)
        for rate, case in summary["rates"].items():
            self.assertEqual(len(case["comparison"]["impulse_response"]["cpu"]["events"]), 3)
            self.assertEqual(case["comparison"]["compared_frames"], 2 * int(rate))
            for mode in ("cpu", "gpu"):
                self.assertTrue(case[mode]["telemetry_valid"])
                self.assertEqual(case[mode]["total_latency_samples"], rates["PDC"][int(rate)][mode])
                state = case[mode]["state"]
                self.assertEqual(state["sha256"], summary["seeds"][mode]["sha256"])
                self.assertEqual(Path(state["path"]).read_bytes(), seed_bytes(mode == "gpu"))
                events = case["comparison"]["impulse_response"][mode]["events"]
                for event, peak in zip(events, PEAKS[int(rate)]):
                    for channel in event["channels"]:
                        self.assertEqual(channel["peak_frame"], peak)
                        self.assertEqual(channel["measured_pdc"], case[mode]["total_latency_samples"])
        self.assertEqual(len(summary["sha256"]), 54)
        for name, digest in summary["sha256"].items():
            self.assertEqual(digest, rates["sha256"](Path(name)))
        for entry in summary["runs"].values():
            self.assertEqual(entry["identity_before"], entry["identity_after"])

    def test_restores_use_nonexistent_positional_model(self):
        positional_models = []

        def restore(argv, **kwargs):
            if "--restore-headless-state" in argv:
                positional_models.append(Path(argv[1]))
                self.assertFalse(positional_models[-1].exists())
            return self.fake(argv, **kwargs)

        self.exercise(restore)
        self.assertEqual(len(positional_models), 6)

    def test_inherited_trace_destination_is_stripped(self):
        def trace_aware(argv, **kwargs):
            self.assertNotIn("PULP_TRACE_PATH", kwargs["env"])
            return self.fake(argv, **kwargs)

        with patch.dict(os.environ, {"PULP_TRACE_PATH": str(self.model)}, clear=False):
            self.exercise(trace_aware)

    def diagnostic(self, fake, reason):
        with self.assertRaisesRegex(ValueError, reason):
            self.exercise(fake)
        self.assertFalse((self.output / "summary.json").exists())
        report = json.loads((self.output / "diagnostic.json").read_text())
        self.assertEqual(report["status"], "diagnostic-only")
        return report

    def test_malformed_or_unbound_direct_seed(self):
        for mode in ("cpu", "gpu"):
            gpu = mode == "gpu"
            valid = seed_bytes(gpu)
            for bad in (b"", valid[:-1], valid + b"x", seed_bytes(not gpu),
                        seed_bytes(gpu, b"wrong model")):
                with self.subTest(mode=mode, size=len(bad)), self.assertRaises(ValueError):
                    rates["validate_seed"](bad, mode, b"test model")

    def test_wrong_direct_seed_with_valid_audio_stops_its_restores(self):
        def wrong(argv, **kwargs):
            result = self.fake(argv, **kwargs)
            if "--gpu" in argv:
                Path(argv[-1]).write_bytes(seed_bytes(True, b"other model"))
            return result

        report = self.diagnostic(wrong, "unexpected gpu seed")
        self.assertNotIn("44100-gpu", report["runs"])
        self.assertIn("44100-cpu", report["runs"])

    def test_crc_valid_wrong_controls(self):
        for mode in ("cpu", "gpu"):
            for params in (CONTROLS[:-1], CONTROLS + CONTROLS[:1], CONTROLS[:-1] + CONTROLS[:1],
                           CONTROLS[:-1] + ((12345, 1),)):
                with self.subTest(mode=mode, last=params[-1]), self.assertRaisesRegex(ValueError, "parameter"):
                    rates["validate_seed"](seed_bytes(mode == "gpu", params=params), mode, b"test model")
            with self.assertRaisesRegex(ValueError, "parameter"):
                rates["validate_seed"](seed_bytes(mode == "gpu", version=2), mode, b"test model")
            for value in (math.nan, math.inf, -math.inf, -0.0001, 1.0001):
                for index, (param_id, _) in enumerate(CONTROLS):
                    params = CONTROLS[:index] + ((param_id, value),) + CONTROLS[index + 1:]
                    with self.subTest(mode=mode, value=value, param_id=param_id), \
                            self.assertRaisesRegex(ValueError, "parameter"):
                        rates["validate_seed"](seed_bytes(mode == "gpu", params=params), mode, b"test model")

    def test_matching_invalid_stores_never_seed_restores(self):
        params = CONTROLS[:-1] + ((2054950105, math.nan),)
        original = seed_bytes
        with patch.dict(self.fake.__globals__, seed_bytes=lambda gpu: original(gpu, params=params)):
            report = self.diagnostic(self.fake, "parameter")
        self.assertFalse(report["seeds"])
        self.assertEqual(set(report["runs"]), {"three-stage", "seed-cpu", "seed-gpu"})

    def test_valid_but_different_direct_controls(self):
        original = seed_bytes
        with patch.dict(self.fake.__globals__,
                        seed_bytes=lambda gpu: original(gpu, control=0.625 if gpu else 0.5)):
            report = self.diagnostic(self.fake, "CPU and GPU seed controls differ")
        self.assertEqual(report["errors"], ["CPU and GPU seed controls differ"])
        stores = report["seeds"]
        self.assertNotEqual(stores["cpu"]["store_sha256"], stores["gpu"]["store_sha256"])
        self.assertEqual(report["direct_48000"]["comparison"]["peak_residual"], 0)

    def test_shared_48k_startup_corruption(self):
        def change(argv, **kwargs):
            result = self.fake(argv, **kwargs)
            if "--save-state" in argv and Path(argv[3]).stem.startswith(("seed-", "48000-")):
                with Path(argv[3]).open("r+b") as stream:
                    stream.seek(44)
                    stream.write(struct.pack("<4f", 0.0014, 0.0014, -0.0014, -0.0014) * 192)
            return result

        report = self.diagnostic(change, "startup silence")
        for prefix in ("seed:", "48000:"):
            self.assertTrue(any(msg.startswith(prefix) and "startup silence" in msg for msg in report["errors"]))

    def test_startup_silence_boundary_both_channels_and_modes(self):
        for mode, stats in zip(("cpu", "gpu"), reports(48000)):
            for channel in (0, 1):
                for frame in (0, 383, 384):
                    wav(self.cpu, 48000)
                    with self.cpu.open("r+b") as stream:
                        stream.seek(44 + 8 * frame + 4 * channel)
                        stream.write(struct.pack("<f", 1e-7))
                    with self.subTest(mode=mode, channel=channel, frame=frame):
                        if frame < 384:
                            with self.assertRaisesRegex(ValueError, "startup silence"):
                                rates["event"](self.cpu, 48000, mode, stats)
                        else:
                            rates["event"](self.cpu, 48000, mode, stats)

    def test_returned_state_mismatch_with_unchanged_audio(self):
        def change(argv, **kwargs):
            result = self.fake(argv, **kwargs)
            if "--restore-headless-state" in argv and Path(argv[3]).stem.startswith("96000-"):
                Path(argv[-1]).write_bytes(seed_bytes("gpu" in Path(argv[3]).stem, control=0.6))
            return result

        report = self.diagnostic(change, "cpu returned state differs")
        self.assertIn("96000-gpu: gpu returned state differs from seed", report["errors"])

    def test_seed_rewritten_and_restored(self):
        def rewrite(argv, **kwargs):
            result = self.fake(argv, **kwargs)
            if "--restore-headless-state" in argv and Path(argv[3]).stem == "96000-cpu":
                seed = Path(argv[-3])
                seed.chmod(0o600)
                seed.write_bytes(seed_bytes(False, control=0.7))
                seed.write_bytes(seed_bytes(False))
                seed.chmod(0o400)
            return result

        self.diagnostic(rewrite, "changed during 96000-cpu")

    def test_late_seed_keeps_independent_waveform_evidence(self):
        def late(argv, **kwargs):
            result = self.fake(argv, **kwargs)
            if "--gpu" in argv:
                deadline = Path(argv[10])
                rows = deadline.read_text().splitlines(keepends=True)
                rows[0] = "12000 2666666 2666666 -12000\n"
                deadline.write_text("".join(rows))
            return result

        report = self.diagnostic(late, "seed-gpu: late callback")
        self.assertEqual(report["direct_48000"]["comparison"]["compared_frames"], 96000)
        self.assertFalse(report["direct_48000"]["gpu"]["telemetry_valid"])
        self.assertIn("96000-gpu", report["runs"])

    def test_missing_artifacts_and_stalled_renderer(self):
        def omit(argv, **kwargs):
            result = self.fake(argv, **kwargs)
            if "--restore-headless-state" in argv:
                stem = Path(argv[3]).stem
                if stem == "96000-gpu":
                    self.assertEqual(kwargs["timeout"], 40)
                    raise subprocess.TimeoutExpired(argv, 40)
                index = {"44100-cpu": -1, "44100-gpu": 10, "48000-cpu": 4, "48000-gpu": 3}.get(stem)
                if index is not None:
                    Path(argv[index]).unlink()
            return result

        report = self.diagnostic(omit, "timed out")
        for name, suffix in (("44100-cpu", "state"), ("44100-gpu", "deadline"),
                             ("48000-cpu", "ns"), ("48000-gpu", "wav")):
            self.assertIn(f"{name}: {name} exited 0, missing evidence ['{name}.{suffix}']", report["errors"])
        self.assertIsNone(report["runs"]["96000-gpu"]["exit"])
        self.assertIn(str(self.output / "96000-gpu.wav"), report["sha256"])

    def test_same_mode_direct_and_restored_must_agree(self):
        def change(argv, **kwargs):
            result = self.fake(argv, **kwargs)
            if "--restore-headless-state" in argv and Path(argv[3]).stem.startswith("48000-"):
                # Below the startup envelope, identical in both restored modes.
                with Path(argv[3]).open("r+b") as stream:
                    stream.seek(44 + 8 * 4000)
                    stream.write(struct.pack("<ff", 0.0001, 0.0001))
            return result

        report = self.diagnostic(change, "restore parity: full render residual")
        self.assertEqual(report["rates"]["48000"]["comparison"]["peak_residual"], 0)

    def test_corrupt_generated_stimulus_before_snapshot(self):
        def corrupt(path, rate):
            expected = rates["impulse"](path, rate)
            path.write_bytes(bytes(path.stat().st_size))
            return expected

        with patch.dict(rates["run"].__globals__, impulse=corrupt):
            report = self.diagnostic(self.fake, "unexpected generated stimulus")
        self.assertFalse(report["runs"])

    def test_transient_replacement_cannot_change_consumed_model_or_audio(self):
        def swap(argv, **kwargs):
            if len(argv) > 3 and "seed-cpu" in argv[3]:
                audio = self.output / "48000-impulse.wav"
                for original, consumed in ((self.model, Path(argv[1])), (audio, Path(argv[2]))):
                    self.assertNotEqual(original, consumed)
                    self.assertEqual(consumed.stat().st_mode & 0o777, 0o400)
                    self.assertEqual(consumed.parent.stat().st_mode & 0o777, 0o500)
                    backup = original.with_suffix(".saved")
                    original.rename(backup)
                    original.write_bytes(b"other bytes")
                    self.assertEqual(consumed.read_bytes(), backup.read_bytes())
                    backup.replace(original)
            return self.fake(argv, **kwargs)

        with self.assertRaisesRegex(ValueError, "changed during seed-cpu"):
            self.exercise(swap)
        self.assertFalse((self.output / "summary.json").exists())

    def test_private_input_rewrite_and_restore_is_rejected(self):
        def rewrite(argv, **kwargs):
            if len(argv) > 3 and "48000-gpu" in argv[3]:
                private = Path(argv[2])
                saved = private.read_bytes()
                private.chmod(0o600)
                private.write_bytes(b"transient")
                private.write_bytes(saved)
                private.chmod(0o400)
            return self.fake(argv, **kwargs)

        with self.assertRaisesRegex(ValueError, "changed during 48000-gpu"):
            self.exercise(rewrite)
        self.assertFalse((self.output / "summary.json").exists())

    def test_bound_model_replacement_is_rejected(self):
        def replace_model(argv, **kwargs):
            result = self.fake(argv, **kwargs)
            if len(argv) > 3 and "44100-cpu" in argv[3]:
                self.model.write_bytes(b"replacement")
            return result

        with self.assertRaisesRegex(ValueError, "bound executable or input changed during 44100-cpu"):
            self.exercise(replace_model)
        self.assertFalse((self.output / "summary.json").exists())

    def test_wrong_model_before_launch(self):
        with patch("subprocess.run") as launch, self.assertRaisesRegex(ValueError, "pinned"):
            rates["run"](self.ns, Path(__file__), self.model, self.output)
        launch.assert_not_called()
        self.assertFalse((self.output / "summary.json").exists())

    def test_stale_summary(self):
        self.output.mkdir()
        summary = self.output / "summary.json"
        summary.write_text('{"status":"qualified"}')
        with patch("subprocess.run") as launch, self.assertRaisesRegex(ValueError, "fresh output"):
            rates["run"](self.ns, Path(__file__), self.model, self.output)
        launch.assert_not_called()
        self.assertFalse(summary.exists())
        self.assertEqual(len(list(self.output.glob("invalidated-*"))), 1)

    def test_failed_exit_and_changed_evidence_are_diagnostic_only(self):
        def fail(argv, **kwargs):
            result = self.fake(argv, **kwargs)
            if "--verify-gpu-host-rates" in argv:
                result.returncode = 1
            elif "96000-gpu" in argv[3]:
                (self.output / "44100-cpu.log").write_text("changed")
            return result

        with self.assertRaisesRegex(ValueError, "three-stage: three-stage exited 1"):
            self.exercise(fail)
        self.assertFalse((self.output / "summary.json").exists())
        report = json.loads((self.output / "diagnostic.json").read_text())
        self.assertEqual(report["status"], "diagnostic-only")
        self.assertIn("changed during run", report["errors"][-1])
        self.assertEqual(len(report["rates"]), 3)


if __name__ == "__main__":
    unittest.main()
