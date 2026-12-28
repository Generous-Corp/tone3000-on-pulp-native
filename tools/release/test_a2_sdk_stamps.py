"""Synthetic parser controls and a real Apple arm64 archive round trip."""

import platform
import subprocess
import sys

import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import a2_sdk_stamps as stamps


class StampFixture(unittest.TestCase):
    def setup_stamps(self, archive, source, dawn):
        self.archive = archive
        self.source, self.dawn = source, dawn
        self.members = {"source.o": f"pulp source stamp: revision={self.source} state=clean;".encode(),
                        "dawn.o": f"pulp dawn revision: {self.dawn};".encode()}
        self.nm = "".join(
            f"{self.archive}:{member}: 0000000000001a60 (__TEXT,__const) external {name}\n"
            for member, name in zip(self.members, (stamps.SOURCE_SYMBOL, stamps.DAWN_SYMBOL))
        )
        self.inventory = ["source.o", "dawn.o"]
        self.machine = "ARM64"
        self.dump_address = 0x1a58
        self.tail = b""
        self.trailing_bytes = b""
        self.header = b"!<arch>\n"
        self.terminated = True
        self.write_archive()

    def write_archive(self):
        self.archive.write_bytes(self.header + b"\0".join(self.members.values()) + self.trailing_bytes)

    def apple(self, command):
        if Path(command[0]).name == "ar":
            return "\n".join(self.inventory) + "\n"
        if Path(command[0]).name == "nm":
            return self.nm.replace(str(self.archive) + ":", command[-1] + ":")
        self.assertEqual(Path(command[0]).name, "otool")
        member = command[-1].split("(")[-1].rstrip(")")
        data = b"padding!" + self.members[member] + (b"\0" if self.terminated else b"") + self.tail
        if "-s" not in command:
            return (f"{command[-1]}:\nMach header\n"
                    f"MH_MAGIC_64 {self.machine} ALL 0x00 OBJECT 5 616 SUBSECTIONS_VIA_SYMBOLS\n"
                    f"Load command 0\n cmd LC_SEGMENT_64\nSection\n sectname __const\n"
                    f" segname __TEXT\n addr 0x1a58\n size {hex(len(data))}\n offset 392\n")
        lines = [f"{command[-1]}:", "Contents of (__TEXT,__const) section"]
        for i in range(0, len(data), 16):
            row = data[i:i + 16]
            words = [row[j:j + 4][::-1].hex() for j in range(0, len(row) - 3, 4)]
            words.extend(f"{b:02x}" for b in row[len(row) // 4 * 4:])
            lines.append(f"{i + self.dump_address:016x} " + " ".join(words))
        return "\n".join(lines) + "\n"


class StampTests(StampFixture):
    def setUp(self):
        root = tempfile.TemporaryDirectory()
        self.addCleanup(root.cleanup)
        self.setup_stamps(Path(root.name) / "libpulp-gpu-audio.a", "a1" * 20, "6b" * 20)

    def verify(self):
        with patch.object(stamps, "_run", side_effect=self.apple):
            return stamps.verify_archive(self.archive, self.source, self.dawn)

    def test_symbols_must_point_at_the_expected_stamp(self):
        verified = self.verify()
        self.assertEqual((verified.source_member, verified.dawn_member), ("source.o", "dawn.o"))
        original = self.nm
        for value in ("1a58", "1a61", "2a00"):
            self.nm = original.replace("1a60", value)
            with self.subTest(value=value), self.assertRaises(stamps.VerificationError):
                self.verify()

    def test_missing_duplicate_and_malformed_symbols(self):
        valid = self.nm
        for case in ("", valid * 2, valid + f"{self.archive}:bad.o: (absolute) external {stamps.SOURCE_SYMBOL}\n",
                     valid.replace("__const", "__cstring"), valid.replace("external", "weak external"),
                     valid.replace("source.o", "nested/file.o"), valid.replace(str(self.archive), "other.a")):
            self.nm = case
            with self.subTest(case=case), self.assertRaises(stamps.VerificationError):
                self.verify()

    def test_rejects_foreign_objects_and_misaddressed_data(self):
        self.machine = "X86_64"
        with self.assertRaises(stamps.VerificationError):
            self.verify()
        self.machine = "ARM64"
        self.dump_address += 4
        with self.assertRaises(stamps.VerificationError):
            self.verify()

    def test_incidental_and_extra_stamps_cannot_supply_provenance(self):
        self.trailing_bytes = b"pulp source stamp: broken"
        self.write_archive()
        with self.assertRaises(stamps.VerificationError):
            self.verify()
        self.header, self.trailing_bytes = b"", b""
        self.write_archive()
        with self.assertRaises(stamps.VerificationError):
            self.verify()

    def test_dirty_wrong_version_and_unterminated_values(self):
        for name, value in self.members.copy().items():
            for wrong in (value.replace(b"clean", b"dirty") if name == "source.o" else value[:-2],
                          value.replace(value[-5:-2], b"def")):
                self.members[name] = wrong
                self.write_archive()
                with self.subTest(name=name), self.assertRaises(stamps.VerificationError):
                    self.verify()
            self.members[name] = value
        self.write_archive()
        self.terminated = False
        with self.assertRaises(stamps.VerificationError):
            self.verify()

    def test_ambiguous_and_missing_members(self):
        for members in (["source.o", "dawn.o", "source.o"], ["dawn.o"],
                        ["source.o", "dawn.o", "dawn.o"]):
            with self.subTest(members=members), self.assertRaisesRegex(
                    stamps.VerificationError, "member"):
                self.inventory = members
                self.verify()

    def test_incomplete_extra_const_section_is_not_ignored(self):
        valid = self.apple(("/usr/bin/otool", "-hvl", "test.a(source.o)"))
        for field in ("addr 0x1a58", "size 0x8"):
            with self.subTest(field=field), self.assertRaises(stamps.VerificationError):
                stamps._const_section(
                    valid + "Section\n sectname __const\n segname __TEXT\n " + field + "\n",
                    "test.a(source.o)")

    def test_inspection_uses_private_bytes_and_rejects_replacement(self):
        original = self.archive.read_bytes()
        inputs = []

        def replace(command):
            path = Path(command[-1].rsplit("(", 1)[0])
            if not inputs:
                other = self.archive.with_suffix(".new")
                other.write_bytes(original)
                other.replace(self.archive)
            inputs.append(path)
            return self.apple(command)

        with patch.object(stamps, "_run", side_effect=replace), self.assertRaisesRegex(
                stamps.VerificationError, "changed"):
            stamps.verify_archive(self.archive, self.source, self.dawn)
        self.assertGreaterEqual(len(inputs), 5)
        self.assertEqual(len(set(inputs)), 1)
        self.assertNotEqual(inputs[0], self.archive)
        self.assertFalse(inputs[0].exists())

    @unittest.skipUnless(sys.platform == "darwin" and platform.machine() == "arm64",
                         "Apple arm64 assembler and archive tools required")
    def test_real_arm64_archive(self):
        # Use two tiny assembler data objects so the native tools, archive
        # member names and section offsets are exercised without an SDK.
        objects = []
        for name, symbol in zip(self.members, (stamps.SOURCE_SYMBOL, stamps.DAWN_SYMBOL)):
            obj = self.archive.parent / name
            asm = (f".section __TEXT,__const\n.quad 0\n.globl {symbol}\n"
                   f'{symbol}:\n.asciz "{self.members[name].decode()}"\n')
            subprocess.run(["/usr/bin/as", "-arch", "arm64", "-o", str(obj), "-"],
                           input=asm, text=True, check=True, timeout=60)
            objects.append(str(obj))
        archive = self.archive.parent / "real sdk.a"
        subprocess.run(["/usr/bin/ar", "-rcs", str(archive), *objects], check=True, timeout=60)
        result = stamps.verify_archive(archive, self.source, self.dawn)
        self.assertEqual((result.source_member, result.dawn_member), tuple(self.members))
        for source, dawn in (("ab" * 20, self.dawn), (self.source, "bc" * 20)):
            with self.subTest(source=source, dawn=dawn), self.assertRaisesRegex(
                    stamps.VerificationError, "expected clean stamp"):
                stamps.verify_archive(archive, source, dawn)
        subprocess.run(["/usr/bin/ar", "-q", str(archive), objects[0]], check=True, timeout=60)
        with self.assertRaises(stamps.VerificationError):
            stamps.verify_archive(archive, self.source, self.dawn)

    def test_invalid_and_zero_shas(self):
        for sha in ("not-a-sha", "0" * 40):
            with self.subTest(sha=sha), self.assertRaises(stamps.VerificationError):
                stamps.verify_archive(self.archive, sha, self.dawn)


if __name__ == "__main__":
    unittest.main()
