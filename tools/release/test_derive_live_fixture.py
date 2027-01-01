import json
import math
from pathlib import Path
import struct
import tempfile
import unittest
from unittest import mock

import derive_live_fixture as tool
import live_a2_evidence as private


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

    def test_missing_fixture_has_no_private_diagnostic(self):
        from contextlib import redirect_stderr
        from io import StringIO
        for command, flag in (("derive", "--source"), ("verify", "--record")):
            args = [command, flag, str(self.dir / "private-take-canary.wav"), "--out-dir", str(self.dir)]
            if command == "derive":
                args.extend(["--record", str(self.dir / "record.json")])
            with self.subTest(command=command), redirect_stderr(StringIO()) as err:
                self.assertEqual(tool.main(args), 2)
                self.assertEqual(err.getvalue().strip(), "refused: invalid or unavailable fixture evidence")

    def test_cli_read_matches_observed_size(self):
        import os
        original = os.fdopen
        size = self.source.stat().st_size
        lengths = []

        def inspect(*args, **kwargs):
            stream = original(*args, **kwargs)
            read = stream.read

            def recorded(limit=-1):
                lengths.append(limit)
                return (read(limit) + b"!")[:size + delta]
            stream.read = recorded
            return stream

        for delta in (0, -1, 1):
            with self.subTest(delta=delta), mock.patch.object(os, "fdopen", inspect):
                if not delta:
                    self.assertEqual(len(private.read_input(self.source, size, "fixture")), size)
                else:
                    with self.assertRaisesRegex(ValueError, "fixture is too large or changed while reading"):
                        private.read_input(self.source, size + 1, "fixture")
        self.assertEqual(lengths, [size + 1] * 3)

    def test_source_limit_precedes_the_read(self):
        with self.source.open("ab") as stream:
            stream.truncate(4 * 1024 * 1024 + 1)
        with mock.patch.object(Path, "read_bytes", side_effect=AssertionError("unbounded source read")), \
                mock.patch("os.fdopen", side_effect=AssertionError("opened oversized source")), \
                self.assertRaisesRegex(ValueError, "original fixture is too large or changed while reading"):
            self.build()

    def test_destination_collisions_preserve_the_pinned_source(self):
        for case in ("source-name", "wav-symlink", "record-source", "record-symlink", "record-wav"):
            with self.subTest(case=case), tempfile.TemporaryDirectory(dir=self.dir) as folder:
                out = Path(folder)
                source = out / ("fixture-44100.wav" if case == "source-name" else "source.wav")
                original = wav(frames=128)
                source.write_bytes(original)
                record = out / "record.json"
                if case == "wav-symlink":
                    (out / "fixture-96000.wav").symlink_to(source)
                elif case == "record-source":
                    record = source
                elif case == "record-symlink":
                    record.symlink_to(source)
                elif case == "record-wav":
                    record = out / "fixture-44100.wav"
                rejected = False
                try:
                    tool.build(source, out, record, expected_sha256=tool.sha256(original))
                except (tool.FixtureError, FileExistsError):
                    rejected = True
                self.assertEqual(source.read_bytes(), original)
                self.assertTrue(rejected, "colliding destinations must be rejected")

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


class RecordContradictions(unittest.TestCase):
    def setUp(self):
        self.dir = Path(tempfile.mkdtemp(dir=Path(__file__).parent))
        self.addCleanup(lambda: __import__("shutil").rmtree(self.dir, ignore_errors=True))
        self.source = self.dir / "source.wav"
        self.source.write_bytes(wav(frames=320))
        self.pin = tool.sha256(self.source.read_bytes())
        self.record = self.dir / "record.json"
        tool.build(self.source, self.dir, self.record, expected_sha256=self.pin)
        self.clean = json.loads(self.record.read_text())
        self.check(self.clean, rebuild=True)

    def check(self, data, rebuild=True):
        self.record.write_text(json.dumps(data))
        return tool.verify(self.record, self.dir, self.source if rebuild else None, rebuild=rebuild,
                           expected_sha256=self.pin)

    def mutated(self, where, key, value):
        data = json.loads(json.dumps(self.clean))
        (data["original"] if where is None else data["derived"][where])[key] = value
        return data

    def test_record_surrogate_bytes_are_refused_before_rebuild(self):
        clean = self.record.read_bytes()
        self.record.write_bytes(b'{"unused":"\xed\xa0\x80",' + clean[1:])
        with self.assertRaisesRegex(ValueError, "^invalid JSON encoding$"):
            tool.verify(self.record, self.dir, self.source, rebuild=True, expected_sha256=self.pin)

    def test_derived_names_and_symlinks_cannot_escape_output_directory(self):
        for name in ("../fixture-44100.wav", str(self.dir / "fixture-44100.wav")):
            with self.subTest(name=name), self.assertRaises(tool.FixtureError):
                self.check(self.mutated(0, "file", name), rebuild=False)
        fixture = self.dir / "fixture-44100.wav"
        outside = self.dir.parent / (self.dir.name + "-outside.wav")
        outside.write_bytes(fixture.read_bytes())
        self.addCleanup(outside.unlink)
        fixture.unlink()
        fixture.symlink_to(outside)
        with self.assertRaises(tool.FixtureError):
            self.check(self.clean, rebuild=False)

    def test_wrong_values_and_types_in_every_row_are_refused_with_or_without_a_rebuild(self):
        cases = [(None, "sample_rate", 44100), (None, "sample_rate", 48000.0), (None, "sample_rate", True),
                 (None, "sample_rate", "48000"), (None, "sample_rate", None), (None, "channels", 1),
                 (None, "channels", 2.0), (None, "channels", True), (None, "frames", 320.0),
                 (None, "frames", 321), (None, "frames", True), (None, "frames", -1), (None, "frames", 0)]
        for index, rate in enumerate((44100, 96000)):
            cases += [(index, "sample_rate", 48000), (index, "sample_rate", float(rate)), (index, "sample_rate", True),
                      (index, "channels", 1), (index, "channels", 2.0), (index, "channels", True),
                      (index, "frames", 1), (index, "frames", float(self.clean["derived"][index]["frames"])),
                      (index, "frames", False)]
        cases += [(0, "sample_rate", 96000), (1, "sample_rate", 44100)]
        for where, key, value in cases:
            for rebuild in (True, False):
                with self.subTest(row=where, field=key, value=repr(value), rebuild=rebuild):
                    with self.assertRaises(ValueError):
                        self.check(self.mutated(where, key, value), rebuild)
        self.check(self.clean, rebuild=False)

    def test_missing_swapped_or_extra_derived_rows_are_refused(self):
        for rows in ([], self.clean["derived"][:1], self.clean["derived"][::-1],
                     self.clean["derived"] + self.clean["derived"][:1]):
            data = json.loads(json.dumps(self.clean))
            data["derived"] = rows
            with self.assertRaises(ValueError):
                self.check(data)
        data = json.loads(json.dumps(self.clean))
        data["original"] = "not an object"
        with self.assertRaises(ValueError):
            self.check(data)

    def test_a_file_whose_header_contradicts_its_consistent_record_is_refused(self):
        # Mono header, repinned record: the record's own numbers agree, the bytes do not.
        row = self.clean["derived"][0]
        path = self.dir / row["file"]
        body = bytearray(path.read_bytes())
        body[22:24] = struct.pack("<H", 1)
        path.write_bytes(body)
        data = json.loads(json.dumps(self.clean))
        data["derived"][0]["sha256"] = tool.sha256(body)
        with self.assertRaises(ValueError):
            self.check(data, rebuild=False)
        # A file of another rate under the right name, repinned.
        body = bytearray(path.read_bytes())
        body[22:24] = struct.pack("<H", 2)
        body[24:28] = struct.pack("<I", 48000)
        body[28:32] = struct.pack("<I", 48000 * 8)
        path.write_bytes(body)
        data["derived"][0]["sha256"] = tool.sha256(body)
        with self.assertRaisesRegex(ValueError, "rate, channels or frame count"):
            self.check(data, rebuild=False)
        # A truncated data chunk.
        path.write_bytes(bytes(body[:-3]))
        data["derived"][0]["sha256"] = tool.sha256(path.read_bytes())
        with self.assertRaises(ValueError):
            self.check(data, rebuild=False)

    def test_repinned_files_with_any_header_field_wrong_are_refused_without_a_rebuild(self):
        path = self.dir / self.clean["derived"][0]["file"]
        good = bytes(path.read_bytes())
        edits = {
            "riff magic": (0, b"RIFX"), "wave magic": (8, b"WAVX"), "fmt marker": (12, b"fmt\0"),
            "data marker": (36, b"dat\0"), "riff size": (4, struct.pack("<I", 1)),
            "fmt size": (16, struct.pack("<I", 18)), "format tag pcm": (20, struct.pack("<H", 1)),
            "64-bit samples": (34, struct.pack("<H", 64)), "bits 16": (34, struct.pack("<H", 16)),
            "block align": (32, struct.pack("<H", 4)), "byte rate": (28, struct.pack("<I", 1)),
            "data size": (40, struct.pack("<I", 0)),
        }
        for name, (at, value) in edits.items():
            body = bytearray(good)
            body[at:at + len(value)] = value
            path.write_bytes(bytes(body))
            data = json.loads(json.dumps(self.clean))
            data["derived"][0]["sha256"] = tool.sha256(bytes(body))
            for rebuild in (False, True):
                with self.subTest(edit=name, rebuild=rebuild):
                    with self.assertRaises(ValueError):
                        self.check(data, rebuild)
        path.write_bytes(good)

    def test_a_file_swapped_between_reads_cannot_pass_a_rebuild(self):
        # The first read returns a repinned, altered payload; any later read of that path returns the genuine bytes.
        row = self.clean["derived"][0]
        path = self.dir / row["file"]
        genuine = path.read_bytes()
        altered = bytearray(genuine)
        altered[100] ^= 0x40
        data = json.loads(json.dumps(self.clean))
        data["derived"][0]["sha256"] = tool.sha256(bytes(altered))
        self.record.write_text(json.dumps(data))
        reads = []
        real = private.read_input

        def swapped(target, limit, role):
            if target == path:
                reads.append(1)
                return bytes(altered) if len(reads) == 1 else genuine
            return real(target, limit, role)

        with mock.patch.object(private, "read_input", swapped):
            with self.assertRaises(ValueError):
                tool.verify(self.record, self.dir, self.source, rebuild=True, expected_sha256=self.pin)
        self.assertEqual(len(reads), 1, "each derived file is read exactly once")

    def test_record_numbers_never_echo_supplied_values(self):
        for where in (None, 0, 1):
            with self.subTest(where=where), self.assertRaisesRegex(tool.FixtureError, "whole number$"):
                self.check(self.mutated(where, "frames", "private-take-canary.wav"))

    def test_verification_source_limit_precedes_descriptor_read(self):
        import os
        with self.source.open("ab") as stream:
            stream.truncate(4 * 1024 * 1024 + 1)
        original = os.fdopen

        def checked(fd, *args, **kwargs):
            self.assertFalse(os.path.samestat(os.fstat(fd), self.source.stat()), "opened oversized source")
            return original(fd, *args, **kwargs)

        with mock.patch("os.fdopen", side_effect=checked), \
                self.assertRaisesRegex(ValueError, "^original fixture is too large or changed while reading$"):
            tool.verify(self.record, self.dir, self.source, expected_sha256=self.pin)

    def test_fixture_success_only_reports_verified_fields(self):
        from contextlib import redirect_stdout
        import io
        self.clean["derived"][1]["private"] = "private-canary.wav"
        self.record.write_text(json.dumps(self.clean))
        verify = tool.verify

        def synthetic_pin(*args, **kwargs):
            return verify(*args, **kwargs, expected_sha256=self.pin)

        with mock.patch.object(tool, "verify", synthetic_pin), redirect_stdout(io.StringIO()) as out:
            self.assertEqual(tool.main(["verify", "--record", str(self.record), "--out-dir", str(self.dir)]), 0)
        self.assertNotIn("private-canary", out.getvalue())
        for row in json.loads(out.getvalue()):
            self.assertEqual(set(row), {"file", "sha256", "sample_rate", "channels", "frames"})

    def test_record_and_derived_limits_precede_read(self):
        for path, limit, role in ((self.record, 65536, "fixture derivation"),
                                  (self.dir / "fixture-44100.wav", 16 * 1024 * 1024, "derived fixture")):
            original = path.read_bytes()
            with path.open("ab") as stream:
                stream.truncate(limit + 1)
            with self.subTest(role=role), mock.patch.object(
                    Path, "read_bytes", side_effect=AssertionError("unbounded fixture read")), \
                    self.assertRaisesRegex(ValueError, role + " is too large or changed while reading"):
                tool.verify(self.record, self.dir, self.source, expected_sha256=self.pin)
            path.write_bytes(original)

    def test_method_fields_need_their_exact_json_types(self):
        for key, bad in (("version", True), ("version", 1.0), ("zero_crossings_each_side", 16.0),
                         ("zero_crossings_each_side", True), ("kaiser_beta", "8.6"), ("name", ["x"])):
            data = json.loads(json.dumps(self.clean))
            data["method"][key] = bad
            for rebuild in (False, True):
                with self.subTest(key=key, value=repr(bad), rebuild=rebuild):
                    with self.assertRaises(ValueError):
                        self.check(data, rebuild)
        # JSON writes true/16.0 exactly this way, so prove the text form is refused too.
        text = self.record.read_text().replace('"version": 1', '"version": true')
        self.record.write_text(text)
        with self.assertRaises(ValueError):
            tool.verify(self.record, self.dir, None, expected_sha256=self.pin)

    def test_source_that_differs_from_the_records_original_is_refused(self):
        other = self.dir / "other.wav"
        other.write_bytes(wav(frames=640))
        with self.assertRaises(ValueError):
            tool.verify(self.record, self.dir, other, rebuild=True, expected_sha256=tool.sha256(other.read_bytes()))

    def test_cli_reports_a_float_rate_instead_of_crashing(self):
        self.record.write_text(json.dumps(self.mutated(0, "sample_rate", 44100.5)))
        self.assertEqual(tool.main(["verify", "--record", str(self.record), "--out-dir", str(self.dir)]), 2)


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
