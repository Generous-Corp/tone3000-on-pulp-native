#!/usr/bin/env python3
"""Derive the 44.1 kHz and 96 kHz live fixtures from the pinned 48 kHz fixture.

The Standalone four-lane capture refuses a fixture whose rate differs from the device rate,
so the other rates need a documented, reproducible conversion. This standard-library tool
reads the pinned stereo 48 kHz WAV, converts it with one fixed windowed-sinc polyphase
resampler, writes each result as a 32-bit float stereo WAV, and writes a JSON record of the
original, the method, and each derived file. All output files must be new; existing files
are never replaced. `verify` recomputes everything from the record.

Output is deterministic: no clock, no randomness, no host paths other than the ones given.
The taps come from math.sin, math.cos and math.exp. If a platform's libm differed in the last
bit, the float32 rounding would almost always hide it, but `verify --rebuild` proves it by
deriving the files again and comparing bytes, and the record names the Python used.
"""
from __future__ import annotations

from contextlib import ExitStack
import hashlib
import json
import math
from pathlib import Path
import platform
import struct
import sys

from live_receipt_schema import PINNED_FIXTURE_SHA256

SCHEMA = "tone3000.live-fixture-derivation.v1"
SOURCE_RATE = 48000
TARGETS = (44100, 96000)
METHOD = {
    "name": "kaiser-windowed-sinc-polyphase",
    "version": 1,
    "zero_crossings_each_side": 16,
    "kaiser_beta": 8.6,
    "cutoff": "min(1, output_rate / input_rate) of the input Nyquist frequency",
    "dc_gain": "every phase kernel normalized to sum 1",
    "edges": "input treated as zero outside the file",
    "output_frames": "floor(input_frames * output_rate / 48000)",
    "arithmetic": "IEEE double, rounded once to float32 (round to nearest even) at output",
    "output_format": "RIFF WAVE IEEE float 32-bit, 2 channels, 44-byte header",
}


class FixtureError(ValueError):
    pass


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def read_wav(data: bytes):
    """Return (rate, channels, samples) where samples[c] is a list of floats in [-1, 1]."""
    if len(data) < 12 or data[:4] != b"RIFF" or data[8:12] != b"WAVE":
        raise FixtureError("the source is not a RIFF WAVE file")
    pos, fmt, payload = 12, None, None
    while pos + 8 <= len(data):
        tag, size = data[pos:pos + 4], struct.unpack_from("<I", data, pos + 4)[0]
        body = data[pos + 8:pos + 8 + size]
        if len(body) != size:
            raise FixtureError("truncated WAVE chunk")
        if tag == b"fmt ":
            fmt = body
        elif tag == b"data":
            payload = body
        pos += 8 + size + (size & 1)
    if fmt is None or payload is None or len(fmt) < 16:
        raise FixtureError("the WAVE file lacks a format or data chunk")
    code, channels, rate, _, align, bits = struct.unpack_from("<HHIIHH", fmt)
    if code == 0xFFFE and len(fmt) >= 26:
        code = struct.unpack_from("<H", fmt, 24)[0]
    if channels != 2:
        raise FixtureError("the source must be stereo")
    if rate != SOURCE_RATE:
        raise FixtureError(f"the source must be {SOURCE_RATE} Hz")
    width = bits // 8
    if align != width * channels or bits % 8 or len(payload) % align:
        raise FixtureError("unsupported WAVE layout")
    frames = len(payload) // align
    if code == 1 and bits == 16:
        values = struct.unpack(f"<{frames * 2}h", payload)
        scale = 1 / 32768
    elif code == 1 and bits == 24:
        values = [int.from_bytes(payload[i:i + 3], "little", signed=True) for i in range(0, len(payload), 3)]
        scale = 1 / 8388608
    elif code == 1 and bits == 32:
        values = struct.unpack(f"<{frames * 2}i", payload)
        scale = 1 / 2147483648
    elif code == 3 and bits == 32:
        values = struct.unpack(f"<{frames * 2}f", payload)
        scale = 1.0
        if not all(math.isfinite(v) for v in values):
            raise FixtureError("the source holds a non-finite sample")
    else:
        raise FixtureError("unsupported sample format")
    return rate, 2, [[v * scale for v in values[c::2]] for c in range(2)]


def write_wav(rate: int, channels) -> bytes:
    frames = len(channels[0])
    body = struct.pack(f"<{frames * 2}f", *[v for pair in zip(*channels) for v in pair])
    header = (b"RIFF" + struct.pack("<I", 36 + len(body)) + b"WAVEfmt " +
              struct.pack("<IHHIIHH", 16, 3, 2, rate, rate * 8, 8, 32) + b"data" + struct.pack("<I", len(body)))
    return header + body


def _i0(x: float) -> float:
    total = term = 1.0
    k = 1
    while term > 1e-17 * total:
        term *= (x / (2 * k)) ** 2
        total += term
        k += 1
    return total


def resample(samples, out_rate: int):
    """Resample one channel list from 48 kHz to out_rate by the method above."""
    g = math.gcd(SOURCE_RATE, out_rate)
    up, down = out_rate // g, SOURCE_RATE // g
    scale = min(1.0, out_rate / SOURCE_RATE)
    half = METHOD["zero_crossings_each_side"] / scale
    beta = METHOD["kaiser_beta"]
    norm = _i0(beta)
    kernels = {}
    for phase in range(up):
        frac = phase / up
        # Tap i sits at distance t = i - frac from the output's source position base + frac,
        # so the taps are the integers with frac - half < i < frac + half.
        first = math.floor(frac - half) + 1
        taps = []
        for i in range(first, math.ceil(frac + half)):
            t = i - frac
            if abs(t) >= half:
                continue
            x = math.pi * scale * t
            sinc = 1.0 if x == 0 else math.sin(x) / x
            taps.append((i, scale * sinc * _i0(beta * math.sqrt(1 - (t / half) ** 2)) / norm))
        total = sum(c for _, c in taps)
        kernels[phase] = [(i, c / total) for i, c in taps]
    frames = len(samples)
    count = frames * up // down
    out = []
    for n in range(count):
        base, phase = divmod(n * down, up)
        acc = 0.0
        for i, c in kernels[phase]:
            j = base + i
            if 0 <= j < frames:
                acc += samples[j] * c
        out.append(acc)
    return out


def derive(source: bytes, out_rate: int) -> bytes:
    _, _, channels = read_wav(source)
    return write_wav(out_rate, [resample(ch, out_rate) for ch in channels])


def check_source(source: bytes, expected_sha256: str):
    if sha256(source) != expected_sha256:
        raise FixtureError("the source is not the pinned fixture: SHA-256 differs")
    return read_wav(source)


def build(source_path: Path, out_dir: Path, record_path: Path, *, expected_sha256: str = PINNED_FIXTURE_SHA256):
    import live_a2_evidence as private

    source = private.read_input(source_path, private.SOURCE_LIMIT, "original fixture")
    rate, _, channels = check_source(source, expected_sha256)
    record = {
        "schema": SCHEMA,
        "original": {"file": source_path.name, "sha256": sha256(source), "sample_rate": rate,
                     "channels": 2, "frames": len(channels[0])},
        "method": METHOD,
        "producer": {"tool": Path(__file__).name, "python": platform.python_version()},
        "derived": [],
    }
    destinations = [out_dir / f"fixture-{target}.wav" for target in TARGETS] + [record_path]
    resolved = [path.resolve() for path in destinations]
    if source_path.resolve() in resolved or len(set(resolved)) != len(resolved):
        raise FixtureError("fixture destinations must be distinct from the source and each other")
    if any(path.exists() or path.is_symlink() for path in destinations):
        raise FixtureError("fixture destinations must be new files; existing outputs are never replaced")
    out_dir.mkdir(parents=True, exist_ok=True)
    # Reserve every destination exclusively before deriving. A concurrent creator
    # or symlink cannot cause a source or prior artifact to be overwritten.
    with ExitStack() as stack:
        outputs = [stack.enter_context(path.open("xb")) for path in destinations]
        for target, output in zip(TARGETS, outputs):
            data = write_wav(target, [resample(ch, target) for ch in channels])
            output.write(data)
            record["derived"].append({"file": f"fixture-{target}.wav", "sha256": sha256(data), "sample_rate": target,
                                      "channels": 2, "frames": (len(data) - 44) // 8})
        outputs[-1].write((json.dumps(record, indent=2, sort_keys=True) + "\n").encode())
    return record


def _same(value, expected):
    """Equality that also requires the same JSON types: no True for 1, no 16.0 for 16."""
    if type(value) is not type(expected):
        return False
    if isinstance(expected, dict):
        return value.keys() == expected.keys() and all(_same(value[key], expected[key]) for key in expected)
    return value == expected


def _exact_int(value, label):
    if type(value) is not int or value < 0:
        raise FixtureError(f"{label} must be a whole number")
    return value


def _check_row(row, label, *, rate, channels=2):
    if not isinstance(row, dict):
        raise FixtureError(f"{label} is not an object")
    for key in ("sample_rate", "channels", "frames"):
        _exact_int(row.get(key), f"{label} {key}")
    if row["sample_rate"] != rate or row["channels"] != channels:
        raise FixtureError(f"{label} must be {rate} Hz with {channels} channels")
    if row["frames"] == 0:
        raise FixtureError(f"{label} has no frames")


def verify(record_path: Path, out_dir: Path, source_path: Path | None = None, *, rebuild: bool = False,
           expected_sha256: str = PINNED_FIXTURE_SHA256, read_bytes=None):
    """Refuse unless every derived file matches its record. With a source, also rederive and compare.

    Every rate, channel count and frame count in the record must be an exact integer, must be the
    one this chain defines, and must agree with the bytes of the file it describes."""
    import live_a2_evidence as private

    def read(path, limit, role):
        if read_bytes is None:
            return private.read_input(path, limit, role)
        # Replay supplies buffers already read under the same limits.
        data = read_bytes(path)
        if len(data) > limit:
            raise FixtureError(f"{role} is too large or changed while reading")
        return data

    record_bytes = read(record_path, private.REPLAY_LIMIT, "fixture derivation")
    record = json.loads(private.json_text(record_bytes))
    if not isinstance(record, dict) or record.get("schema") != SCHEMA or not _same(record.get("method"), METHOD):
        raise FixtureError("the record is not this tool's schema and method")
    original = record.get("original")
    _check_row(original, "the original", rate=SOURCE_RATE)
    if original.get("sha256") != expected_sha256:
        raise FixtureError("the record's original is not the pinned fixture")
    derived = record.get("derived")
    if not isinstance(derived, list) or len(derived) != len(TARGETS):
        raise FixtureError("the record must list the 44100 and 96000 Hz files")
    for row, target in zip(derived, TARGETS):
        _check_row(row, f"the {target} Hz row", rate=target)
        if row["frames"] != original["frames"] * target // SOURCE_RATE:
            raise FixtureError(f"the {target} Hz row's frame count does not follow from the original's")
    payloads = {}
    for row, target in zip(derived, TARGETS):
        name = f"fixture-{target}.wav"
        if row.get("file") != name:
            raise FixtureError(f"the {target} Hz file must be {name}")
        path = out_dir / name
        if path.resolve().parent != out_dir.resolve() or not path.is_file():
            raise FixtureError(f"{name} must be a regular file inside the output directory")
        data = read(path, private.DERIVED_LIMIT, "derived fixture")
        payloads[row["file"]] = data
        if sha256(data) != row["sha256"]:
            raise FixtureError(f"{row['file']} does not match the record's SHA-256")
        rate, channels, frames = _float_wav_shape(data)
        if (rate, channels, frames) != (row["sample_rate"], row["channels"], row["frames"]):
            raise FixtureError(f"{row['file']} does not match the record's rate, channels or frame count")
    if source_path is not None:
        source = read(source_path, private.SOURCE_LIMIT, "original fixture")
        rate, channels, samples = check_source(source, expected_sha256)
        if (sha256(source), rate, channels, len(samples[0])) != (
                original["sha256"], original["sample_rate"], original["channels"], original["frames"]):
            raise FixtureError("the source differs from the record's original")
    if rebuild:
        if source_path is None:
            raise FixtureError("--rebuild needs --source")
        for row in derived:
            if derive(source, row["sample_rate"]) != payloads[row["file"]]:
                raise FixtureError(f"{row['file']} is not what the method derives from the source")
    return record


def _float_wav_shape(data: bytes):
    """Return (rate, channels, frames) after checking the whole 44-byte header this tool writes."""
    if len(data) < 44:
        raise FixtureError("not a derived fixture file")
    if data[:4] != b"RIFF" or data[8:12] != b"WAVE" or data[12:16] != b"fmt " or data[36:40] != b"data":
        raise FixtureError("not a derived fixture file: RIFF, WAVE, fmt and data markers are required")
    riff_size, fmt_size, code, channels, rate, byte_rate, align, bits = struct.unpack_from("<IIHHIIHH", data, 4)[0:1] + \
        struct.unpack_from("<IHHIIHH", data, 16)
    if riff_size != len(data) - 8 or fmt_size != 16:
        raise FixtureError("a derived fixture's RIFF size or format chunk size is wrong")
    if code != 3 or channels != 2 or bits != 32:
        raise FixtureError("a derived fixture must be 32-bit float stereo")
    if align != channels * bits // 8 or byte_rate != rate * align:
        raise FixtureError("a derived fixture's block alignment or byte rate is wrong")
    if (len(data) - 44) % align or struct.unpack_from("<I", data, 40)[0] != len(data) - 44:
        raise FixtureError("a derived fixture's data length is wrong")
    return rate, channels, (len(data) - 44) // align


def main(argv=None):
    import live_a2_evidence as private

    parser = private.EvidenceParser(prog="derive_live_fixture.py", description=__doc__, allow_abbrev=False)
    sub = parser.add_subparsers(dest="command", required=True)
    one = sub.add_parser("derive")
    one.add_argument("--source", type=Path, required=True)
    one.add_argument("--out-dir", type=Path, required=True)
    one.add_argument("--record", type=Path, required=True)
    two = sub.add_parser("verify")
    two.add_argument("--record", type=Path, required=True)
    two.add_argument("--out-dir", type=Path, required=True)
    two.add_argument("--source", type=Path)
    two.add_argument("--rebuild", action="store_true", help="derive again from --source and compare bytes")
    args = parser.parse_args(argv)
    try:
        if args.command == "derive":
            record = build(args.source, args.out_dir, args.record)
        else:
            record = verify(args.record, args.out_dir, args.source, rebuild=args.rebuild)
    except (OSError, ValueError, KeyError, TypeError, struct.error, RecursionError, OverflowError):
        print("refused: invalid or unavailable fixture evidence", file=sys.stderr)
        return 2
    # A record may contain extra private metadata. Print only verified fields.
    print(json.dumps([{key: row[key] for key in ("file", "sha256", "sample_rate", "channels", "frames")}
                      for row in record["derived"]], indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
