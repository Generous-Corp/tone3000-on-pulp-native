#!/usr/bin/env python3
"""Exercise real headless state restore. This does not qualify GPU delivery."""
import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import wave
import zlib


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def legacy_rig(state, tag):
    """Construct a real one-block T3R2 or T3R3 rig inside a valid Pulp envelope."""
    magic, version, store_size, plugin_size = struct.unpack_from("<4sIII", state)
    start = 16 + store_size
    require((magic, version, start + plugin_size + 4) == (b"PLST", 1, len(state)),
            "unexpected seed envelope")
    rig = state.index(b"T3R4", start)
    require(state[rig + 4:rig + 9] == struct.pack("<IB", 1, 0), "expected one NAM")
    # R2 predates gain/mix. R3 includes gain/mix but predates model size and flags.
    end = rig + (9 if tag == b"T3R2" else 21)
    payload = state[start:rig] + tag + state[rig + 4:end] + state[rig + 29:-4]
    body = state[:12] + struct.pack("<I", len(payload)) + state[16:start] + payload
    return body + struct.pack("<I", zlib.crc32(body))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("renderer", type=Path)
    parser.add_argument("model", type=Path)
    args = parser.parse_args()
    renderer = args.renderer.resolve(strict=True)
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        model = root / "original.nam"
        model.write_bytes(args.model.read_bytes())
        audio = root / "input.wav"
        with wave.open(str(audio), "wb") as wav:
            wav.setparams((2, 2, 48000, 0, "NONE", ""))
            wav.writeframes(b"".join(struct.pack("<hh", (i % 257 - 128) * 18, (i % 113 - 56) * 46)
                                     for i in range(8193)))
        cpu = root / "cpu.state"
        gpu = root / "gpu.state"
        delay = ["--reference-chain-delay", "384"]

        def run(label, *options, output=None, reject=None, trace=None, source=model):
            destination = output or root / (label + ".wav")
            cmd = [renderer, source, audio, destination, *options]
            env = os.environ.copy()
            env.pop("PULP_TRACE_PATH", None)
            if trace is not None:
                env["PULP_TRACE_PATH"] = str(trace)
            result = subprocess.run(cmd, capture_output=True, text=True, timeout=30, env=env)
            if reject:
                require(result.returncode == 1 and reject in result.stderr,
                        f"{label} did not reject the invalid input as expected: {result}")
                if not output:
                    require(not destination.exists(), f"{label} wrote output after rejection")
                return
            require(result.returncode == 0, f"{label}: {result.stderr}")
            data = destination.read_bytes()
            require(len(data) == 44 + 8193 * 8 and data[:4] == b"RIFF", f"{label}: wrong WAV size")
            samples = struct.unpack("<16386f", data[44:])
            require(all(map(math.isfinite, samples)) and any(samples), f"{label}: invalid audio")
            return samples, result.stdout

        original, _ = run("direct", "--save-state", cpu)
        # The GPU descriptor has no condition DSP. A zero-gain Linear model
        # on that branch changes the A1 waveform without changing its weights.
        conditioned = root / "conditioned.nam"
        document = json.loads(model.read_bytes())
        document["sample_rate"] = 48000
        document["config"]["condition_dsp"] = {
            "architecture": "Linear", "version": "0.5.0", "sample_rate": 48000,
            "config": {"receptive_field": 1, "bias": False}, "weights": [0.0]}
        conditioned.write_text(json.dumps(document))
        control, _ = run("condition-cpu", "--pace", "on", source=conditioned)
        preferred, log = run("condition-gpu", "--gpu", "on", source=conditioned)
        require(control != original and preferred == control,
                "GPU preference dropped the A1 condition DSP or changed its CPU output")
        require("total_latency_samples=0 gpu_stages=0 " in log and "gpu_blocks=0 fallback_blocks=0 " in log,
                "conditioned A1 must stay on CPU with zero added latency")
        print("A1 condition DSP preserved on CPU with GPU preferred")
        aligned, _ = run("reference", *delay)
        requested, preferred_log = run("gpu-seed", "--gpu", "on", "--save-state", gpu)
        delayed_path = "total_latency_samples=384 gpu_stages=1 "
        delayed = delayed_path in preferred_log
        expected_path = delayed_path if delayed else "total_latency_samples=0 gpu_stages=0 "
        require(expected_path in preferred_log, "unexpected A1 GPU stage count or latency")
        if not delayed:
            require(requested == original, "unavailable GPU changed the direct CPU waveform")
        # A gain change exercises the per-block startup taps on the noncompact path.
        gains = root / "gain.state"
        edited, _ = run("with-gain", "--block-settings", "0,0.47,0.45,0.85", *delay,
                        "--save-state", gains)
        # R2 has no normalization flag. A newly loaded NAM has normalization on.
        defaults = root / "defaults.state"
        run("old-defaults", "--block-settings", "0,0.5,0.5,-1,0,0", "--save-state", defaults)
        model.unlink()
        saved = {state: state.read_bytes() for state in (cpu, gpu, gains, defaults)}
        require(len(set(saved.values())) == 4, "expected distinct saved rigs")

        def restored(label, state, *options):
            returned = root / (label + ".state")
            samples, log = run(label, "--restore-headless-state", state, *options,
                               "--save-state", returned)
            require(returned.read_bytes() == saved[state], f"{label}: state changed")
            require(("gpu_blocks=" in log) == (state == gpu), f"{label}: wrong GPU preference")
            if state == gpu:
                require(expected_path in log, f"{label}: GPU stage count or latency changed on restore")
            return samples

        ordinary = restored("ordinary", cpu)
        # WAV samples are interleaved. Both channels must follow the 25 ms ramp,
        # then match the direct render through the partial final block.
        fade_error = max(abs(y - x * min(1.0, (i // 2 + 1) / 1200))
                         for i, (x, y) in enumerate(zip(original, ordinary)))
        require(fade_error < 1e-6, f"ordinary restored CPU fade or tail error {fade_error}")
        print("CPU fade and tail peak", fade_error, "frames", len(ordinary) // 2)
        # Compare every interleaved sample including startup and the partial final block.
        # A delayed stage can use its aligned CPU shadow. Without a prepared
        # stage the restored audio must instead follow the ordinary CPU fade.
        recovered = restored("requested", gpu)
        peak = max(abs(x - y) for x, y in zip(requested if delayed else ordinary, recovered))
        require(peak <= 10 ** (-95 / 20), f"GPU-requested restore changed audio: {peak}")
        print("GPU-requested peak", peak, "frames", len(requested) // 2)
        for label, state, expected in (("aligned", cpu, aligned), ("edited", gains, edited)):
            actual = restored(label, state, *delay)
            peak = max(abs(x - y) for x, y in zip(actual, expected))
            require(peak <= 1e-6, f"{label}: direct versus restored CPU reference peak {peak}")
            print(label, "peak", peak, "frames", len(actual) // 2)

        for version in ("T3R2", "T3R3"):
            legacy = root / (version + ".state")
            legacy.write_bytes(legacy_rig(saved[gains], version.encode("ascii")))
            current = root / (version + "-canonical.state")
            first, _ = run(version, "--restore-headless-state", legacy, "--save-state", current)
            saved[current] = current.read_bytes()
            # R2 has all-default settings, so the serializer uses its compact R1 form.
            expected_tag = b"T3R1" if version == "T3R2" else b"T3R4"
            offset = legacy.read_bytes().index(version.encode("ascii"), 16)
            require(saved[current][offset:offset + 4] == expected_tag,
                    f"{version}: rig was not upgraded")
            expected = defaults if version == "T3R2" else gains
            require(saved[current] == saved[expected], f"{version}: migrated settings changed")
            require(restored(version + "-repeat", current) == first, f"{version}: upgrade changed audio")
            print(version, "canonical restore passed")

        bad = root / "bad.state"
        store_only = saved[cpu][16:16 + struct.unpack_from("<I", saved[cpu], 8)[0]]
        for data in (None, b"", b"invalid", store_only, saved[cpu][:-1], saved[cpu] + b"junk"):
            if data is not None:
                bad.write_bytes(data)
            run("invalid", "--restore-headless-state", bad,
                reject="regular headless state" if data is None else "state")
        with bad.open("wb") as oversized:
            oversized.truncate(129 * 1024 * 1024 + 1)
        run("oversized", "--restore-headless-state", bad, reject="state length")
        run("gpu-delay", "--restore-headless-state", gpu, *delay, reject="saved CPU state")
        restore = ["--restore-headless-state", cpu]
        for option in (["--gpu", "on"], ["--cabinet", audio], ["--state", gpu],
                       ["--instances", "2"], ["--append-model", model], ["--vst3", model],
                       ["--block-settings", "0,0.5,0.5,1"], ["--default-state", "on"]):
            run("override", *restore, *option, reject="no rig overrides")
        run("duplicate", *restore, *restore, reject="one nonempty")
        run("empty", "--restore-headless-state", "", reject="one nonempty")
        alias = root / "alias"
        os.link(cpu, alias)
        for option in ([alias], ["--save-state", cpu], ["--metrics", alias],
                       ["--deadline-telemetry", alias]):
            run("overwrite", *option, *restore, reject="Cannot overwrite")
        for output in (cpu, alias):
            run("overwrite-trace", *restore, reject="Cannot overwrite", trace=output)
        run("overwrite-audio", *restore, output=alias, reject="Cannot overwrite")
        original_wav = audio.read_bytes()
        wav_alias = root / "wav-alias"
        os.link(audio, wav_alias)
        for source in (audio, wav_alias):
            run("source-wav", *restore, output=source, reject="Cannot overwrite")
            run("state-on-wav", *restore, "--save-state", source, reject="Cannot overwrite")
            run("trace-on-wav", *restore, trace=source, reject="Cannot overwrite")
            require(audio.read_bytes() == original_wav, "overwrote input WAV")

        target = root / "shared"
        subdir = root / "subdir"
        subdir.mkdir()
        candidates = [target, subdir / ".." / "shared"]
        if sys.platform in ("darwin", "win32"):
            candidates.append(root / "SHARED")
        if sys.platform == "darwin":
            dangling = root / "dangling"
            dangling.symlink_to(target)
            candidates.append(dangling)
        for other in candidates:
            run("same-output", *restore, "--save-state", other, output=target,
                reject="Conflicting output")
            run("same-telemetry", other, *restore, "--deadline-telemetry", target,
                reject="Conflicting output")
            run("same-trace", *restore, "--metrics", other, trace=target,
                reject="Conflicting output")
            require(not target.exists(), "created a conflicting output")
        target.write_bytes(b"existing output")
        link = root / "hardlink"
        os.link(target, link)
        run("alias-output", link, *restore, "--save-state", target, reject="Conflicting output")
        require(target.read_bytes() == b"existing output", "changed a conflicting output")
        for state, data in saved.items():
            require(state.read_bytes() == data, f"overwrote {state.name}")
            print(state.name, len(data), hashlib.sha256(data).hexdigest())
        print("Headless state restore checks passed")


if __name__ == "__main__":
    main()
