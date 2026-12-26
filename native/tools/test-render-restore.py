#!/usr/bin/env python3
"""Exercise real headless state restore. This does not qualify GPU delivery."""
import argparse
import hashlib
import math
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import wave


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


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

        def run(label, *options, output=None, reject=None):
            destination = output or root / (label + ".wav")
            cmd = [renderer, model, audio, destination, *options]
            result = subprocess.run(cmd, capture_output=True, text=True, timeout=30)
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
        aligned, _ = run("reference", *delay)
        run("gpu-seed", "--gpu", "on", "--save-state", gpu)
        # A gain change exercises the per-block startup taps on the noncompact path.
        gains = root / "gain.state"
        edited, _ = run("with-gain", "--block-settings", "0,0.47,0.45,0.85", *delay,
                        "--save-state", gains)
        model.unlink()
        saved = {state: state.read_bytes() for state in (cpu, gpu, gains)}
        require(len(set(saved.values())) == 3, "expected distinct saved rigs")

        def restored(label, state, *options):
            returned = root / (label + ".state")
            samples, log = run(label, "--restore-headless-state", state, *options,
                               "--save-state", returned)
            require(returned.read_bytes() == saved[state], f"{label}: state changed")
            require(("gpu_blocks=" in log) == (state == gpu), f"{label}: wrong GPU preference")
            return samples

        ordinary = restored("ordinary", cpu)
        require(ordinary[:2400] != original[:2400], "ordinary restored CPU lost its startup fade")
        restored("requested", gpu)
        for label, state, expected in (("aligned", cpu, aligned), ("edited", gains, edited)):
            actual = restored(label, state, *delay)
            peak = max(abs(x - y) for x, y in zip(actual, expected))
            require(peak <= 1e-6, f"{label}: direct versus restored CPU reference peak {peak}")
            print(label, "peak", peak, "frames", len(actual) // 2)

        bad = root / "bad.state"
        for data in (None, b"", b"invalid", saved[cpu][:-1], saved[cpu] + b"junk"):
            if data is not None:
                bad.write_bytes(data)
            run("invalid", "--restore-headless-state", bad,
                reject="regular headless state" if data is None else "state")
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
        for option in ([alias], ["--save-state", cpu], ["--metrics", alias]):
            run("overwrite", *option, *restore, reject="Cannot overwrite")
        run("overwrite-audio", *restore, output=alias, reject="Cannot overwrite")
        for state, data in saved.items():
            require(state.read_bytes() == data, f"overwrote {state.name}")
            print(state.name, len(data), hashlib.sha256(data).hexdigest())
        print("Headless state restore checks passed")


if __name__ == "__main__":
    main()
