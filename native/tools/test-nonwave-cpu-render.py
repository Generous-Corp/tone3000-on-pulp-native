#!/usr/bin/env python3
"""Exercise portable CPU rendering for NAM Linear, LSTM and ConvNet models.

The fixtures are intentionally tiny and synthesized in memory. This proves only
that the native CPU path loads and isolates these formats. It does not claim
catalog, GPU, realtime, or host support.
"""
import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import struct
import subprocess
import tempfile
from typing import Optional


SAMPLE_RATES = (44100, 48000, 96000)
FRAMES = 8193
RESTORE_FADE_FRAMES = 1200


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def write_input(path: Path, sample_rate: int, variant: int) -> None:
    write_float_input(path, sample_rate, variant, 1.0)


def write_float_input(path: Path, sample_rate: int, variant: int, gain: float) -> None:
    """Write a deterministic IEEE-float WAV so scaled lane inputs are exact."""
    frames = []
    for i in range(FRAMES):
        if variant == 0:
            left = (i % 257 - 128) * 18 / 32768.0
            right = (i % 113 - 56) * 46 / 32768.0
        else:
            left = ((i * 7) % 199 - 99) * 21 / 32768.0
            right = ((i * 11) % 127 - 63) * 31 / 32768.0
        frames.append(struct.pack("<ff", left * gain, right * gain))
    payload = b"".join(frames)
    fmt = struct.pack("<4sIHHIIHH", b"fmt ", 16, 3, 2, sample_rate,
                      sample_rate * 8, 8, 32)
    data = struct.pack("<4sI", b"data", len(payload)) + payload
    path.write_bytes(struct.pack("<4sI4s", b"RIFF", 4 + len(fmt) + len(data), b"WAVE") + fmt + data)


def write_models(root: Path) -> dict[str, Path]:
    linear = root / "linear.nam"
    linear.write_text(json.dumps({
        "version": "0.7.0",
        "architecture": "Linear",
        "config": {"receptive_field": 1, "bias": False,
                   "in_channels": 1, "out_channels": 1,
                   "implementation": "direct"},
        "weights": [0.5],
        "sample_rate": 48000,
    }))
    # One-layer 1x1 LSTM. The g gate receives input and the other gates are
    # biased open enough to make per-lane scaled inputs observably distinct.
    weights = [0.0] * 16
    weights[4] = 1.0  # g gate input coefficient
    weights[8] = 5.0  # input-gate bias
    weights[9] = -5.0  # forget-gate bias
    weights[11] = 5.0  # output-gate bias
    weights[14] = 1.0  # head weight
    lstm = root / "lstm.nam"
    lstm.write_text(json.dumps({
        "version": "0.7.0",
        "architecture": "LSTM",
        "config": {"num_layers": 1, "input_size": 1,
                   "hidden_size": 1, "in_channels": 1, "out_channels": 1},
        "weights": weights,
        "sample_rate": 48000,
    }))
    # One two-tap convolution and a linear head. Both taps are nonzero so
    # the independent lane comparison also checks history across callbacks.
    convnet = root / "convnet.nam"
    convnet.write_text(json.dumps({
        "version": "0.7.0",
        "architecture": "ConvNet",
        "config": {"channels": 1, "dilations": [1], "activation": "Tanh",
                   "batchnorm": False, "in_channels": 1, "out_channels": 1},
        "weights": [0.25, 0.5, 0.0, 1.0, 0.0],
        "sample_rate": 48000,
    }))
    return {"Linear": linear, "LSTM": lstm, "ConvNet": convnet}


def read_float_wav(path: Path, sample_rate: int = 48000) -> tuple[bytes, tuple[float, ...]]:
    data = path.read_bytes()
    # This renderer writes a canonical 44-byte IEEE float header. Check the
    # full format and frame count before comparing lanes or restored tails.
    size = FRAMES * 8
    header = struct.pack("<4sI8sIHHIIHH4sI", b"RIFF", 36 + size, b"WAVEfmt ",
                         16, 3, 2, sample_rate, sample_rate * 8, 8, 32, b"data", size)
    require(len(data) == 44 + size and data[:44] == header,
            f"{path.name}: expected {FRAMES} stereo float frames at {sample_rate} Hz")
    samples = struct.unpack_from(f"<{FRAMES * 2}f", data, 44)
    require(all(math.isfinite(sample) for sample in samples), f"{path.name}: nonfinite output")
    require(any(abs(sample) > 1e-8 for sample in samples), f"{path.name}: silent output")
    return data, samples


def run(renderer: Path, model: Path, audio: Path, output: Path, *, instances=1,
        timing: Optional[Path] = None, lanes: Optional[Path] = None, gpu=False,
        save_state: Optional[Path] = None, restore_state: Optional[Path] = None):
    source = model if restore_state is None else Path("missing-positional-model.nam")
    command = [str(renderer), str(source), str(audio), str(output)]
    if timing is not None:
        command.append(str(timing))
    command += ["--block", "64", "--instances", str(instances)]
    if lanes is not None:
        command += ["--lane-output-prefix", str(lanes)]
    if gpu:
        command += ["--gpu", "on"]
    if save_state is not None:
        command += ["--save-state", str(save_state)]
    if restore_state is not None:
        command += ["--restore-headless-state", str(restore_state)]
    env = os.environ.copy()
    env.pop("PULP_TRACE_PATH", None)
    result = subprocess.run(command, capture_output=True, text=True, timeout=30, env=env)
    require(result.returncode == 0,
            f"{model.name} {instances} instance(s) failed\nstdout={result.stdout}\nstderr={result.stderr}")
    rate, = struct.unpack_from("<I", audio.read_bytes(), 24)
    data, samples = read_float_wav(output, rate)
    return result.stdout, samples, data


def test_model(renderer: Path, model: Path, root: Path) -> None:
    # Different input fixtures must produce different nontrivial CPU output.
    input_a = root / "input-a.wav"
    input_b = root / "input-b.wav"
    write_input(input_a, 48000, 0)
    write_input(input_b, 48000, 1)
    out_a = root / f"{model.stem}-a.wav"
    out_b = root / f"{model.stem}-b.wav"
    stdout_a, _, bytes_a = run(renderer, model, input_a, out_a)
    _, _, bytes_b = run(renderer, model, input_b, out_b)
    require(bytes_a != bytes_b, f"{model.stem}: differing inputs produced identical output")
    require("host_rate=48000" in stdout_a and "gpu_stages=0" in stdout_a,
            f"{model.stem}: unexpected 48 kHz eligibility telemetry")

    # A changed model parameter must change the rendered bytes. This catches a
    # regression that bypasses NAM processing and merely forwards the input.
    variant = root / f"{model.stem}-variant.nam"
    document = json.loads(model.read_text())
    if document["architecture"] == "Linear":
        document["weights"] = [1.0]
    elif document["architecture"] == "LSTM":
        document["weights"][4] = 0.5
    elif document["architecture"] == "ConvNet":
        document["weights"][1] = 0.25
    else:
        raise ValueError("Missing model perturbation")
    variant.write_text(json.dumps(document))
    variant_output = root / f"{model.stem}-variant.wav"
    _, _, variant_bytes = run(renderer, variant, input_a, variant_output)
    require(variant_bytes != bytes_a,
            f"{model.stem}: changing model weights did not change CPU output")

    # Four isolated headless instances use the same model but scaled lane inputs.
    four = root / f"{model.stem}-four.wav"
    timing = root / f"{model.stem}-four.timings"
    lane_prefix = root / f"{model.stem}-lane"
    four_stdout, _, four_bytes = run(renderer, model, input_a, four, instances=4,
                                     timing=timing, lanes=lane_prefix)
    require("instances=4" in four_stdout and "gpu_instances=0" in four_stdout,
            f"{model.stem}: four-instance telemetry was not CPU-only")
    require(four_bytes == bytes_a, f"{model.stem}: isolated main instance diverged")
    lane_bytes = []
    lane_samples = []
    for index in range(2, 5):
        lane = root / f"{lane_prefix.name}-{index}.wav"
        lane_data, lane_data_samples = read_float_wav(lane)
        lane_bytes.append(lane_data)
        lane_samples.append(lane_data_samples)
    require(len(set(lane_bytes + [four_bytes])) == 4,
            f"{model.stem}: four instance outputs were not isolated")
    for index, gain in enumerate((0.875, 0.75, 0.625)):
        scaled_input = root / f"{model.stem}-scaled-{index}.wav"
        write_float_input(scaled_input, 48000, 0, gain)
        independent = root / f"{model.stem}-independent-{index}.wav"
        _, independent_samples, _ = run(renderer, model, scaled_input, independent)
        require(len(lane_samples[index]) == len(independent_samples),
                f"{model.stem}: lane {index + 2} sample count changed")
        lane_error = max(abs(x - y) for x, y in zip(lane_samples[index], independent_samples))
        require(lane_error <= 1e-7,
                f"{model.stem}: lane {index + 2} diverged from isolated render by {lane_error}")

    # State restore must preserve the rig and converge after the documented fade.
    state = root / f"{model.stem}.state"
    baseline = root / f"{model.stem}-baseline.wav"
    run(renderer, model, input_a, baseline, save_state=state)
    restored = root / f"{model.stem}-restored.wav"
    _, restored_samples, _ = run(renderer, model, input_a, restored, restore_state=state)
    _, baseline_samples = read_float_wav(baseline)
    require(len(restored_samples) == len(baseline_samples), f"{model.stem}: restore length changed")
    tail_start = RESTORE_FADE_FRAMES * 2
    tail_error = max(abs(x - y) for x, y in zip(baseline_samples[tail_start:], restored_samples[tail_start:]))
    require(tail_error <= 1e-7, f"{model.stem}: restored CPU tail diverged by {tail_error}")

    # The non-WaveNet GPU request is an explicit, safe CPU fallback.
    gpu_output = root / f"{model.stem}-gpu-request.wav"
    gpu_stdout, _, gpu_bytes = run(renderer, model, input_a, gpu_output, gpu=True)
    require("GPU unavailable:" in gpu_stdout and "gpu_stages=0" in gpu_stdout,
            f"{model.stem}: GPU request did not report safe CPU fallback")
    require(gpu_bytes == bytes_a, f"{model.stem}: safe GPU fallback changed CPU audio")

    # Native host rates remain renderable on the CPU path.
    for rate in SAMPLE_RATES:
        audio = root / f"input-{rate}.wav"
        write_input(audio, rate, 1)
        output = root / f"{model.stem}-{rate}.wav"
        rate_stdout, _, rate_bytes = run(renderer, model, audio, output)
        require(f"host_rate={rate}" in rate_stdout and "gpu_stages=0" in rate_stdout,
                f"{model.stem}: unsupported host-rate telemetry at {rate}")
        variant_rate = root / f"{model.stem}-variant-{rate}.wav"
        _, _, variant_rate_bytes = run(renderer, variant, audio, variant_rate)
        require(variant_rate_bytes != rate_bytes,
                f"{model.stem}: model weights did not affect CPU output at {rate} Hz")

    print(model.stem, "CPU render, input separation, four-instance isolation, restore tail, fallback, and rates passed")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("renderer", type=Path)
    args = parser.parse_args()
    renderer = args.renderer.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="tone3000-nonwave-") as temporary:
        root = Path(temporary)
        models = write_models(root)
        for model in models.values():
            test_model(renderer, model, root)
        manifest = {
            "architectures": sorted(models),
            "renderer_sha256": hashlib.sha256(renderer.read_bytes()).hexdigest(),
            "models": {path.name: hashlib.sha256(path.read_bytes()).hexdigest()
                       for path in root.glob("*.nam")},
            "sample_rates": SAMPLE_RATES,
            "instances": [1, 4],
            "gpu_claim": "none; non-WaveNet request must report safe CPU fallback",
        }
        print(json.dumps(manifest, sort_keys=True))


if __name__ == "__main__":
    main()
