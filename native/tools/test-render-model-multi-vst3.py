#!/usr/bin/env python3
"""Exercise four VST3 slots without loading any headless model processors."""
from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
import random
import re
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
            ([*model, "--vst3", first, "--deadline-telemetry", second], "Cannot overwrite"),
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
        # Shell redirection opens the regular file before the renderer starts.
        # Keep a sentinel and use append-only descriptors so the test detects
        # writes made by a refused invocation without introducing truncation.
        redirect_base = [root / "absent.nam", audio, root / "redirect.wav"]
        redirect_cases = (
            (redirect_base + [root / "redirect.timings"], root / "redirect.timings", {}),
            (redirect_base, root / "redirect.wav", {}),
            (redirect_base + ["--pace", "on", "--deadline-telemetry", root / "redirect.deadlines"],
             root / "redirect.deadlines", {}),
            (redirect_base + [root / "redirect.timings", "--instances", "4",
                             "--lane-output-prefix", root / "redirect-lane"],
             root / "redirect-lane-2.wav", {}),
            (redirect_base + ["--save-state", root / "redirect.state"], root / "redirect.state", {}),
            (redirect_base + ["--metrics", root / "redirect.metrics"], root / "redirect.metrics", {}),
            (redirect_base + ["--thread-report", root / "redirect.threads"], root / "redirect.threads", {}),
            (redirect_base + ["--pace", "on"], root / "redirect.trace", {"PULP_TRACE_PATH": str(root / "redirect.trace")}),
        )

        def expect_redirect(arguments, redirected: Path, stream: str, extra_env: dict[str, str] | None = None) -> None:
            if not redirected.exists():
                redirected.write_bytes(b"keep redirected content\n")
            before = redirected.read_bytes()
            environment = os.environ.copy()
            environment.pop("PULP_TRACE_PATH", None)
            if extra_env:
                environment.update(extra_env)
            with redirected.open("ab") as stream_file:
                kwargs = {"stdout": subprocess.PIPE, "stderr": subprocess.PIPE}
                kwargs[stream] = stream_file
                result = subprocess.run([renderer, *arguments], text=True, check=False,
                                        timeout=60, env=environment, **kwargs)
            if result.returncode == 0:
                raise AssertionError(f"expected {stream} alias refusal: {result.stdout} {result.stderr}")
            if stream == "stdout" and "Conflicting output" not in result.stderr:
                raise AssertionError(f"stdout alias lost the explicit refusal: {result.stderr}")
            if redirected.read_bytes() != before:
                raise AssertionError(f"{stream} alias wrote into the refused destination")

        for arguments, destination, environment in redirect_cases:
            expect_redirect(arguments, destination, "stdout", extra_env=environment)
            expect_redirect(arguments, destination, "stderr", extra_env=environment)

        model_input = root / "redirect-model.nam"
        model_input.write_bytes(b"model input sentinel\n")
        fake_vst3 = root / "redirect-plugin.vst3"
        fake_vst3.write_bytes(b"vst3 input sentinel\n")
        load_state = root / "redirect-load.state"
        load_state.write_bytes(b"load state sentinel\n")
        invalid_audio = root / "invalid.wav"
        invalid_audio.write_bytes(b"must be refused before decoding")
        input_alias = root / "redirect-model-alias.nam"
        os.link(model_input, input_alias)
        input_redirect_cases = (
            ([model_input, invalid_audio, root / "invalid-output.wav"], invalid_audio, {}),
            ([model_input, audio, root / "redirect-input.wav"], input_alias, {}),
            ([model_input, audio, root / "redirect-input.wav", "--restore-headless-state", load_state], load_state, {}),
            ([model_input, audio, root / "redirect-input.wav", "--cabinet", invalid_audio], invalid_audio, {}),
            ([model_input, audio, root / "redirect-input.wav", "--append-ir", invalid_audio], invalid_audio, {}),
            ([model_input, audio, root / "redirect-input.wav", "--append-model", fake_vst3], fake_vst3, {}),
            ([model_input, audio, root / "redirect-input.wav"], audio, {}),
            ([model_input, audio, root / "redirect-input.wav"], model_input, {}),
            ([model_input, audio, root / "redirect-input.wav", "--vst3", fake_vst3,
              "--state", load_state], load_state, {}),
            ([model_input, audio, root / "redirect-input.wav", "--vst3", fake_vst3,
              "--state", load_state], fake_vst3, {}),
        )
        for arguments, source, environment in input_redirect_cases:
            expect_redirect(arguments, source, "stdout", extra_env=environment)
            expect_redirect(arguments, source, "stderr", extra_env=environment)

        vst_flags = ["--vst3", fake_vst3, "--default-state", "on"]
        for args in ([model_input, audio, fake_vst3, *vst_flags],
                     [*redirect_base, fake_vst3, *vst_flags],
                     [*redirect_base, *vst_flags, "--save-state", fake_vst3]):
            result = subprocess.run([renderer, *args], text=True, capture_output=True, check=False, timeout=60)
            if result.returncode == 0 or "Cannot overwrite" not in result.stderr:
                raise AssertionError(f"VST3 input collision did not stop the render: {result.stderr}")
            if fake_vst3.read_bytes() != b"vst3 input sentinel\n":
                raise AssertionError("VST3 input was modified")

        bundle = root / "consumed.vst3"
        bundle_contents = bundle / "Contents"
        bundle_contents.mkdir(parents=True)
        bundle_output = bundle_contents / "blocked.wav"
        bundle_output.write_bytes(b"keep bundle content\n")
        bundle_result = subprocess.run(
            [renderer, model_input, audio, bundle_output, "--vst3", bundle, "--default-state", "on"],
            text=True, capture_output=True, check=False, timeout=60)
        if bundle_result.returncode == 0 or "inside the VST3 bundle" not in bundle_result.stderr:
            raise AssertionError(f"expected output inside VST3 bundle refusal: {bundle_result.stdout} {bundle_result.stderr}")
        if bundle_output.read_bytes() != b"keep bundle content\n":
            raise AssertionError("bundle refusal altered its protected contents")

        bundle_alias = root / "outside-bundle.wav"
        os.link(bundle_output, bundle_alias)
        bundle_args = [*redirect_base, "--vst3", bundle, "--default-state", "on"]
        for stream in ("stdout", "stderr"):
            expect_redirect(bundle_args, bundle_output, stream)
            expect_redirect(bundle_args, bundle_alias, stream)
        result = subprocess.run([renderer, *bundle_args, "--save-state", bundle_alias],
                                text=True, capture_output=True, check=False, timeout=60)
        if result.returncode == 0 or "Cannot overwrite" not in result.stderr:
            raise AssertionError(f"VST3 member hard link was missed: {result.stderr}")
        if bundle_output.read_bytes() != b"keep bundle content\n":
            raise AssertionError("VST3 member was modified through an alias")

        # A failed parse cannot authorize diagnostics on a redirected file.
        invalid = ["--a2-control-role", "invalid"]
        for arguments, destination in (
            ([model_input, audio], audio),
            ([*redirect_base, *invalid], audio),
            ([*redirect_base, *invalid, "--save-state", saved], saved),
            ([*redirect_base, "--a2-control-role", "isolated", "--a2-control-role", "reference"], redirect_base[2]),
            ([*redirect_base, "--instances", "4", "--lane-output-prefix", root / "redirect-lane",
              "--missing-value"], root / "redirect-lane-3.wav"),
            ([*bundle_args, *invalid], bundle_alias),
        ):
            expect_redirect(arguments, destination, "stderr")
        print("PASS: invalid options, redirected diagnostics and VST3 members preserved")

        hard_target = root / "hard-timing.ns"
        hard_alias = root / "hard-timing-alias.ns"
        hard_target.write_bytes(b"keep this receipt\n")
        os.link(hard_target, hard_alias)
        hard_arguments = redirect_base + [hard_target]
        expect_redirect(hard_arguments, hard_alias, "stdout")
        expect_redirect(hard_arguments, hard_alias, "stderr")
        if hard_target.read_bytes() != b"keep this receipt\n":
            raise AssertionError("redirection altered an existing timing receipt")
        print(f"PASS: {2 * (len(redirect_cases) + len(input_redirect_cases) + 1)} redirected paths refused without writes")
    print(f"PASS: {len(cases)} invocations refused")


def write_float_stereo(path: Path, frames: list[tuple[float, float]]) -> None:
    payload = b"".join(struct.pack("<ff", left, right) for left, right in frames)
    fmt = struct.pack("<4sIHHIIHH", b"fmt ", 16, 3, 2, 48000, 48000 * 8, 8, 32)
    data = struct.pack("<4sI", b"data", len(payload)) + payload
    path.write_bytes(struct.pack("<4sI4s", b"RIFF", 4 + len(fmt) + len(data), b"WAVE") + fmt + data)


def read_float_stereo(path: Path) -> tuple[float, ...]:
    data = path.read_bytes()
    if len(data) < 44 or data[:4] != b"RIFF" or data[8:12] != b"WAVE" or data[20:22] != b"\x03\x00":
        raise AssertionError(f"{path.name}: expected a stereo Float32 WAV")
    payload = data[44:]
    if len(payload) % 8:
        raise AssertionError(f"{path.name}: malformed stereo Float32 payload")
    return struct.unpack(f"<{len(payload) // 4}f", payload)


def write_a2_model(path: Path) -> None:
    """The signal-bearing two-tier fixture of A2Fixture.hpp, a2SignalBytes()."""
    kernels = [6] * 14 + [15, 15] + [6] * 7
    dilations = [1, 3, 7, 17, 41, 101, 239]
    dilations = dilations * 2 + [1, 13] + dilations

    def wavenet(channels: int) -> dict:
        layer = {
            "input_size": 1, "condition_size": 1, "channels": channels, "bottleneck": channels,
            "groups_input": 1, "groups_input_mixin": 1, "kernel_sizes": kernels, "dilations": dilations,
            "activation": [{"type": "LeakyReLU", "negative_slope": 0.01}] * 23,
            "gating_mode": ["none"] * 23, "secondary_activation": [None] * 23,
            "layer1x1": {"active": True, "groups": 1},
            "head1x1": {"active": False, "out_channels": channels, "groups": 1},
            "head": {"out_channels": 1, "kernel_size": 16, "head_dilation": 1, "bias": True},
            "conv_pre_film": False, "activation_post_film": {"active": False, "shift": True},
            "slimmable": None}
        weights = [0.0] * (1871 if channels == 3 else 12146)
        weights[0] = 1.0
        weights[channels] = 0.25
        weights[2 * channels + 6 * channels * channels] = 0.5 if channels == 3 else 1.0
        weights[len(weights) - 2 - 16 * channels + 15] = 1.0
        weights[-1] = 1.0
        return {"architecture": "WaveNet", "version": "0.7.0", "sample_rate": 48000.0,
                "metadata": {"loudness": -18.5, "input_level_dbu": None},
                "config": {"in_channels": 1, "out_channels": 1, "head_scale": 0.02, "condition_dsp": None,
                           "head": None, "layers": [layer]}, "weights": weights}

    path.write_text(json.dumps({
        "architecture": "SlimmableContainer", "version": "0.7.0", "sample_rate": 48000,
        "metadata": {"output_level_dbu": 3.0}, "weights": [],
        "config": {"submodels": [{"max_value": 0.375, "model": wavenet(3)},
                                 {"max_value": 1.0, "model": wavenet(8)}]}}))


def expect_worker_records(result: subprocess.CompletedProcess, instances: int, label: str) -> None:
    """Every instance has a prepared A2 stage and reports its workers once. A CPU render has none.

    test-a2-adapter checks the same record with running workers.
    """
    if len(re.findall(r" a2_(?:lite|full)_stages=1\b", result.stdout)) != (instances + 1 if instances > 1 else 1):
        raise AssertionError(f"{label}: a rig has no prepared A2 stage: {result.stdout}")
    records = [line for line in result.stderr.splitlines() if line.startswith("a2_worker ")]
    if len(records) != instances or any(
            not re.fullmatch(rf"a2_worker index={index} lead_blocks=[0-9]+ realtime=0 sdk_fallback=0", line)
            for index, line in enumerate(records)):
        raise AssertionError(f"{label}: wrong A2 worker records: {records}")


def check_partial_a2_lanes(renderer: Path, model: Path) -> None:
    """A partial CPU A2 capture keeps ordinary lane gains and accepts an impulse."""
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        frames = [(0.0, 0.0)] * 4097
        frames[2] = (0.25, 0.25)
        audio = root / "partial-impulse.wav"
        write_float_stereo(audio, frames)
        output = root / "partial.wav"
        timings = root / "partial.timings"
        prefix = root / "partial-lane"
        command = [renderer, model, audio, output, timings, "--gate", "off", "--block", "128",
                   "--instances", "4", "--lane-output-prefix", prefix]
        result = subprocess.run(command, text=True, capture_output=True, check=False, timeout=60)
        if result.returncode:
            raise AssertionError(f"partial A2 impulse was rejected: {result.stdout} {result.stderr}")
        if len(timings.read_text().splitlines()) != 33:
            raise AssertionError("partial A2 capture did not record its final callback")
        expect_worker_records(result, 4, "four lanes with a partial last callback")

        for lane, gain in enumerate((0.875, 0.75, 0.625), 2):
            scaled = root / f"scaled-{lane}.wav"
            write_float_stereo(scaled, [(left * gain, right * gain) for left, right in frames])
            baseline = root / f"baseline-{lane}.wav"
            baseline_result = subprocess.run(
                [renderer, model, scaled, baseline, "--gate", "off", "--block", "128"],
                text=True, capture_output=True, check=False, timeout=60)
            if baseline_result.returncode:
                raise AssertionError(f"lane {lane} baseline failed: {baseline_result.stderr}")
            expect_worker_records(baseline_result, 1, "single render with a partial last callback")
            actual = read_float_stereo(root / f"partial-lane-{lane}.wav")
            expected = read_float_stereo(baseline)
            if len(actual) != 2 * len(frames) or len(expected) != len(actual):
                raise AssertionError(f"lane {lane} changed its frame count")
            if not all(math.isfinite(sample) for sample in actual + expected) or not any(expected):
                raise AssertionError(f"lane {lane} did not produce a finite non-silent comparison")
            error = max(abs(left - right) for left, right in zip(actual, expected))
            if error > 1e-6:
                raise AssertionError(f"lane {lane} used Walsh modulation in an ordinary partial capture: {error}")
        # Four identical inputs have no extra lane buffers. They must
        # remain an ordinary render even with a whole number of callbacks.
        write_float_stereo(audio, frames[:-1])
        common = subprocess.run(command[:-2], text=True, capture_output=True, check=False, timeout=60)
        if common.returncode or "a2_renderer_header" in common.stdout:
            raise AssertionError(f"shared inputs treated as independent lanes: {common.stderr}")
        expect_worker_records(common, 4, "four instances with one shared input")
        deadline = root / "paced.deadline"
        paced = subprocess.run([renderer, model, audio, output, timings, "--pace", "on", "--gate", "off",
                                "--block", "128", "--deadline-telemetry", deadline],
                               text=True, capture_output=True, check=False, timeout=60)
        if paced.returncode or "a2_renderer_header role=reference" not in paced.stdout:
            raise AssertionError(f"single A2 reference failed (exit {paced.returncode}): {paced.stderr}")
        expect_worker_records(paced, 1, "single A2 reference")
        for path, label in ((timings, "timing_sha256"), (deadline, "deadline_sha256")):
            payload = path.read_bytes()
            if (b"\r" in payload or len(payload.splitlines()) != 32 or
                    f"{label}={hashlib.sha256(payload).hexdigest()}" not in paced.stdout):
                raise AssertionError(f"{label} did not cover the exact 32 lines on disk: {paced.stdout}")
        # Unlike the shared input case, this takes every per-lane report path.
        # Worker reporting must not read a host after release, even on CPU.
        rng = random.Random(302)
        write_float_stereo(audio, [(x, 0.77*x) for x in
                                   (rng.uniform(-0.3, 0.3) for _ in range(4096))])
        multi = subprocess.run(command, text=True, capture_output=True, check=False, timeout=60)
        if (multi.returncode or "a2_renderer_header role=reference" not in multi.stdout or
                multi.stdout.count("instance_gpu index=") != 4):
            raise AssertionError(f"four A2 references failed (exit {multi.returncode}): {multi.stderr}")
        expect_worker_records(multi, 4, "four A2 references")
    print("PASS: partial A2 impulse, shared inputs, timing digests and single/four A2 teardown")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--renderer", type=Path, required=True)
    parser.add_argument("--vst3", type=Path, help="TONE3000 bundle for the four-slot runtime regression")
    parser.add_argument("--a2-model", type=Path,
                        help="A2 .nam for the partial-lane regression instead of the generated one")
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
    if args.a2_model:
        check_partial_a2_lanes(args.renderer.resolve(strict=True), args.a2_model.resolve(strict=True))
    else:
        with tempfile.TemporaryDirectory() as tmp:
            write_a2_model(Path(tmp) / "a2.nam")
            check_partial_a2_lanes(args.renderer.resolve(strict=True), Path(tmp) / "a2.nam")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
