import json
import math
from pathlib import Path
import struct
import tempfile
import unittest

import derive_live_fixture as tool


def wav(rate=48000, channels=2, frames=2400, freq=1000.0, bits=16):
    values = []
    for n in range(frames):
        for c in range(channels):
            values.append(int(0.5 * 32767 * math.sin(2 * math.pi * freq * n / rate + c)))
    body = struct.pack(f"<{len(values)}h", *values)
    return (b"RIFF" + struct.pack("<I", 36 + len(body)) + b"WAVEfmt " +
            struct.pack("<IHHIIHH", 16, 1, channels, rate, rate * channels * 2, channels * 2, 16) +
            b"data" + struct.pack("<I", len(body)) + body)


class DeriveLiveFixture(unittest.TestCase):
    def setUp(self):
        self.dir = Path(tempfile.mkdtemp(dir=Path(__file__).parent))
        self.addCleanup(lambda: __import__("shutil").rmtree(self.dir, ignore_errors=True))
        self.source = self.dir / "source.wav"
        self.source.write_bytes(wav())
        self.pin = tool.sha256(self.source.read_bytes())

    def build(self, name="a"):
        out = self.dir / name
        record = tool.build(self.source, out, self.dir / f"{name}.json", expected_sha256=self.pin)
        return out, record

    def test_reproducible_bytes_and_record(self):
        first, record = self.build("a")
        second, _ = self.build("b")
        for rate in tool.TARGETS:
            name = f"fixture-{rate}.wav"
            self.assertEqual((first / name).read_bytes(), (second / name).read_bytes())
        self.assertEqual((self.dir / "a.json").read_bytes(), (self.dir / "b.json").read_bytes())
        self.assertEqual(record["original"], {"file": "source.wav", "sha256": self.pin, "sample_rate": 48000,
                                              "channels": 2, "frames": 2400})
        self.assertEqual([(r["sample_rate"], r["frames"]) for r in record["derived"]], [(44100, 2205), (96000, 4800)])
        for row in record["derived"]:
            self.assertEqual(row["sha256"], tool.sha256((first / row["file"]).read_bytes()))
        self.assertEqual(record["method"]["version"], 1)
        self.assertEqual(record["method"]["kaiser_beta"], 8.6)

    def test_conversion_keeps_tone_frequency_and_level(self):
        out, _ = self.build()
        for rate in tool.TARGETS:
            data = (out / f"fixture-{rate}.wav").read_bytes()
            frames = (len(data) - 44) // 8
            left = struct.unpack_from(f"<{frames * 2}f", data, 44)[0::2]
            mid = left[frames // 4: 3 * frames // 4]
            self.assertAlmostEqual(max(abs(v) for v in mid), 0.5, delta=0.01)
            # 1 kHz: count rising zero crossings in the middle half.
            crossings = sum(1 for a, b in zip(mid, mid[1:]) if a < 0 <= b)
            expected = 1000.0 * len(mid) / rate
            self.assertAlmostEqual(crossings, expected, delta=1.5)

    def test_refuses_wrong_rate_channels_and_unpinned_source(self):
        for name, data in (("44k", wav(rate=44100)), ("mono", wav(channels=1)), ("junk", b"not a wav"),
                           ("short", wav()[:50])):
            with self.subTest(name):
                self.source.write_bytes(data)
                with self.assertRaises(tool.FixtureError):
                    tool.build(self.source, self.dir / "x", self.dir / "x.json",
                               expected_sha256=tool.sha256(data))
        self.source.write_bytes(wav(freq=999.0))
        with self.assertRaisesRegex(tool.FixtureError, "not the pinned fixture"):
            tool.build(self.source, self.dir / "x", self.dir / "x.json", expected_sha256=self.pin)
        self.assertEqual(tool.main(["derive", "--source", str(self.source), "--out-dir", str(self.dir / "y"),
                                    "--record", str(self.dir / "y.json")]), 2)

    def test_verify_refuses_file_that_does_not_match_record(self):
        out, _ = self.build()
        record = self.dir / "a.json"
        tool.verify(record, out, self.source, rebuild=True, expected_sha256=self.pin)
        target = out / "fixture-96000.wav"
        good = target.read_bytes()
        target.write_bytes(good[:-4] + struct.pack("<f", 0.25))
        with self.assertRaisesRegex(tool.FixtureError, "does not match the record's SHA-256"):
            tool.verify(record, out, expected_sha256=self.pin)
        # A tampered file with a re-pinned record still fails the rebuild from the source.
        data = json.loads(record.read_text())
        data["derived"][1]["sha256"] = tool.sha256(target.read_bytes())
        record.write_text(json.dumps(data))
        tool.verify(record, out, expected_sha256=self.pin)
        with self.assertRaisesRegex(tool.FixtureError, "not what the method derives"):
            tool.verify(record, out, self.source, rebuild=True, expected_sha256=self.pin)
        target.write_bytes(good)
        # A record for another method or another original is refused.
        data["method"]["kaiser_beta"] = 9.0
        record.write_text(json.dumps(data))
        with self.assertRaisesRegex(tool.FixtureError, "schema and method"):
            tool.verify(record, out, expected_sha256=self.pin)
        data["method"]["kaiser_beta"] = 8.6
        record.write_text(json.dumps(data))
        with self.assertRaisesRegex(tool.FixtureError, "not the pinned fixture"):
            tool.verify(record, out, expected_sha256="0" * 64)

    def test_pinned_constant_and_cli_verify(self):
        self.assertEqual(tool.PINNED_FIXTURE_SHA256, "dc83b0f90c0ee5032cd4147c20532296ec4e2d7a742dcf1ff57ce32134a52f80")
        out, _ = self.build()
        # The CLI checks against the real pinned digest, so this synthetic record is refused.
        self.assertEqual(tool.main(["verify", "--record", str(self.dir / "a.json"), "--out-dir", str(out)]), 2)


def direct(samples, rate):
    """Windowed-sinc convolution straight from the definition, with no polyphase tables:
    every source sample within 16 zero crossings of the output's source position."""
    scale = min(1.0, rate / 48000)
    radius = 16 / scale
    beta = 8.6
    out = []
    for n in range(len(samples) * rate // 48000):
        center = n * 48000 / rate
        taps = []
        for k in range(math.floor(center - radius), math.ceil(center + radius) + 1):
            d = k - center
            if abs(d) >= radius:
                continue
            x = math.pi * scale * d
            sinc = math.sin(x) / x if x else 1.0
            arg = beta * math.sqrt(1 - (d / radius) ** 2)
            window = math.fsum((arg / 2) ** (2 * j) / math.factorial(j) ** 2 for j in range(40))
            taps.append((k, sinc * window))
        total = math.fsum(w for _, w in taps)
        out.append(math.fsum(samples[k] * w for k, w in taps if 0 <= k < len(samples)) / total)
    return out


class Resampler(unittest.TestCase):
    def test_every_phase_matches_direct_convolution_at_both_rates(self):
        samples = [math.sin(0.8 * i) * math.cos(0.19 * i) for i in range(320)]
        for rate in tool.TARGETS:
            with self.subTest(rate=rate):
                actual, expected = tool.resample(samples, rate), direct(samples, rate)
                self.assertEqual(len(actual), len(expected))
                wrong = [n for n, (a, e) in enumerate(zip(actual, expected)) if abs(a - e) > 1e-10]
                self.assertEqual(wrong, [], f"{len(wrong)} frames differ from direct convolution")
        # 147 phases of the 44.1 kHz kernel all occur in 320 input frames.
        self.assertGreaterEqual(len(tool.resample(samples, 44100)), 294)

    def test_rightmost_tap_of_44100_phases_is_used(self):
        # Output 11 has source position 11 + 143/147, so the tap at +18 lies inside the 17.4 radius.
        samples = [0.0] * 64
        samples[29] = 1.0
        value = tool.resample(samples, 44100)[11]
        self.assertAlmostEqual(value, -4.473097112521384e-05, delta=1e-12)
        self.assertAlmostEqual(value, direct(samples, 44100)[11], delta=1e-12)

    def test_96000_impulse_is_symmetric_about_its_exact_source_position(self):
        samples = [0.0] * 200
        samples[100] = 1.0
        out = tool.resample(samples, 96000)
        self.assertAlmostEqual(out[200], 1.0, delta=1e-9)
        for k in range(1, 40):
            self.assertAlmostEqual(out[200 + k], out[200 - k], delta=1e-12)


if __name__ == "__main__":
    unittest.main()
