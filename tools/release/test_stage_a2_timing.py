"""Synthetic input and build checks. No calibration measurements are authorized here."""
import argparse
import contextlib
import hashlib
import io
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

import stage_a2_calibration as records
import stage_a2_timing as timing
import a2_release_timing as release_timing
from a2_measured_timing import measured_header, timing_link_blob
from test_a2_measured_timing import _json, _manifest, PROVIDER, LITE
from validate_v004 import APPROVED_SDK, APPROVED_SDK_V005

SDK = APPROVED_SDK.sdk
# Dawn is recorded alongside the Pulp source commit in the release contract.
DAWN = "34b40be8613254ef6e726db2c1f856707f9fbfb5"


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def arm64_macho(section=None, suffix=b"", *, prefix=b""):
    """Minimal thin arm64 Mach-O fixture with an optional DATA_CONST section."""
    commands = b""
    payload = b""
    if section is not None:
        offset = 32 + 152 + len(prefix)
        payload = section
        segment = struct.pack(
            "<II16sQQQQiiII",
            0x19, 152, b"__DATA_CONST\0".ljust(16, b"\0"),
            0x100000000, ((offset + len(payload) + 0xFFF) // 0x1000) * 0x1000,
            0, offset + len(payload), 3, 3, 1, 0,
        )
        section_command = struct.pack(
            "<16s16sQQIIIIIIII",
            b"__t3k_a2_timing\0".ljust(16, b"\0"), b"__DATA_CONST\0".ljust(16, b"\0"),
            0x100000000 + offset, len(payload), offset, 3, 0, 0, 0, 0, 0, 0,
        )
        commands = segment + section_command
    else:
        commands = struct.pack(
            "<II16sQQQQiiII",
            0x19, 72, b"__DATA_CONST\0".ljust(16, b"\0"),
            0x100000000, 0, 0, 0, 3, 3, 0, 0,
        )
    header = struct.pack("<8I", 0xfeedfacf, 0x0100000c, 0, 8,
                         1, len(commands), 0, 0)
    return header + commands + prefix + payload + suffix


def fixtures(directory, sdk=SDK, provider=PROVIDER, *,
             revision=APPROVED_SDK.pulp, dawn_revision=DAWN):
    directory.mkdir()
    raw, table = _manifest()
    table.update(sdk_version=sdk, provider_build=provider)
    calibration = dict(sdk_version=sdk, provider_build=provider, records=[])
    for item in table["records"]:
        name = item["filename"]
        record = json.loads(raw[name])
        record["sdk"].update(revision=revision, dawn_revision=dawn_revision)
        raw[name] = _json(record)
        item["sha256"] = hashlib.sha256(raw[name]).hexdigest()
        calibration["records"].append(dict(filename=name, sha256=item["sha256"]))
    for name, data in raw.items():
        (directory / name).write_bytes(data)
    first = directory / "calibration.json"
    second = directory / "timing.json"
    first.write_bytes(_json(calibration))
    second.write_bytes(_json(table))
    return {
        "T3K_A2_CALIBRATION_MANIFEST": first,
        "T3K_A2_CALIBRATION_MANIFEST_SHA256": digest(first),
        "T3K_A2_CALIBRATION_PROVIDER_BUILD": provider,
        "T3K_A2_TIMING_MANIFEST": second,
        "T3K_A2_TIMING_MANIFEST_SHA256": digest(second),
    }


class TimingStaging(unittest.TestCase):
    def setUp(self):
        # This fixture stages a GPU release; v0.0.4 ships none in production.
        reviewed = mock.patch.dict(records.RELEASE_A2_PAIRS, {"0.0.4": ("Mac17,7-26C62-lite.json", "Mac17,7-26C62-full.json")})
        reviewed.start()
        self.addCleanup(reviewed.stop)
        temp = tempfile.TemporaryDirectory(prefix=".timing-stage-", dir=Path(__file__).resolve().parent)
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.prepare_inputs(self.root)

    def prepare_inputs(self, root, **revisions):
        self.options = fixtures(root / "approved files", **revisions)
        self.stage = root / "stage"
        self.table = self.stage / timing.TIMING_HEADER
        self.args = argparse.Namespace(
            mode="generate", output=str(self.stage), sdk_version=SDK, provider_build=PROVIDER,
            calibration=str(self.options["T3K_A2_CALIBRATION_MANIFEST"]),
            calibration_sha256=self.options["T3K_A2_CALIBRATION_MANIFEST_SHA256"],
            timing=str(self.options["T3K_A2_TIMING_MANIFEST"]),
            timing_sha256=self.options["T3K_A2_TIMING_MANIFEST_SHA256"])
        with contextlib.redirect_stdout(io.StringIO()):
            records.stage(argparse.Namespace(
                manifest=self.args.calibration, manifest_sha256=self.args.calibration_sha256,
                release_version="0.0.4", sdk_version=SDK, provider_build=PROVIDER, output=str(self.stage)))

    def invoke(self, mode="audit", **changed):
        args = vars(self.args).copy()
        args.update(mode=mode, **changed)
        return timing.stage_timing(argparse.Namespace(**args))

    def linked_fixture(self):
        self.invoke("generate")
        pins = records.approval_pins(Path(self.args.calibration).read_bytes(), SDK, PROVIDER)
        staged = {name: (self.stage / records.RESOURCE_NAME / name).read_bytes()
                  for name in pins}
        timing_bytes = Path(self.args.timing).read_bytes()
        table = measured_header(timing_bytes, pins, staged, SDK, PROVIDER)
        identity = timing.timing_identity(self.args.calibration_sha256,
                                          self.args.timing_sha256, table)
        linked = timing_link_blob(timing_bytes, staged, SDK, PROVIDER,
                                  self.args.calibration_sha256, self.args.timing_sha256, identity)
        first = json.loads(next(iter(staged.values())))
        return pins, staged, timing_bytes, identity, linked, first["sdk"]["revision"], first["sdk"]["dawn_revision"]

    def verify_image(self, image, timing_bytes, pins, staged, pulp, dawn):
        binary = self.root / "Fixture"
        binary.write_bytes(image)
        release_timing.verify_linked_table(
            binary, timing_bytes, self.args.calibration_sha256, SDK, PROVIDER,
            pins, staged, pulp, dawn)

    def test_reproducible_table_and_read_only_audit(self):
        with self.assertRaises(FileNotFoundError):
            self.invoke()
        self.invoke("generate")
        initial = self.table.read_bytes()
        self.assertIn(b"a2MeasuredTimingApprovals", initial)
        inode = self.table.stat().st_ino
        self.invoke()
        self.invoke("generate")
        self.assertEqual(self.table.stat().st_ino, inode)
        self.table.write_bytes(b"tampered")
        with self.assertRaisesRegex(ValueError, "header differs"):
            self.invoke()
        self.assertEqual(self.table.read_bytes(), b"tampered")
        self.invoke("generate")
        self.assertEqual(self.table.read_bytes(), initial)

    def test_both_digests_and_the_target_are_independent_requirements(self):
        for bad in [dict(timing_sha256="f"*64), dict(calibration_sha256="f"*64),
                    dict(timing_sha256="a"*63), dict(sdk_version="9.9.9"),
                    dict(provider_build="other")]:
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                self.invoke("generate", **bad)
        self.assertFalse(self.table.exists())

    def test_darwin_image_requires_the_actual_linked_section(self):
        pins, staged, timing_bytes, identity, linked, pulp, dawn = self.linked_fixture()
        self.verify_image(arm64_macho(linked), timing_bytes,
                          pins, staged, pulp, dawn)

    def test_linked_table_requires_approved_pulp_and_recorded_dawn(self):
        contract = Path(__file__).with_name("README.md").read_text()
        source = f"https://github.com/Generous-Corp/pulp/commit/{APPROVED_SDK.pulp}"
        self.assertIn(f"{source}). Its Dawn stamp is `{DAWN}`.", " ".join(contract.split()))

        def verify(fixture):
            pins, staged, timing_bytes, _, linked, _, _ = fixture
            self.verify_image(arm64_macho(linked), timing_bytes,
                              pins, staged, APPROVED_SDK.pulp, DAWN)

        verify(self.linked_fixture())
        # Recompute both manifest hashes and linked rows for each one-bit change.
        for field, value in (("revision", APPROVED_SDK.pulp), ("dawn_revision", DAWN)):
            with self.subTest(field=field):
                root = self.root / field
                root.mkdir()
                self.prepare_inputs(root, **{field: f"{int(value, 16) ^ 1:040x}"})
                changed = self.linked_fixture()
                with self.assertRaisesRegex(ValueError, "does not match the Pulp and Dawn revisions"):
                    verify(changed)

    def test_marker_only_does_not_prove_a_linked_table(self):
        pins, staged, timing_bytes, identity, linked, pulp, dawn = self.linked_fixture()
        with self.assertRaisesRegex(ValueError, "mismatched timing rows"):
            self.verify_image(arm64_macho(None, identity + b"\0"), timing_bytes,
                              pins, staged, pulp, dawn)

    def test_worker_digest_bytes_are_not_independent_approval_markers(self):
        path = Path(self.args.timing)
        table = json.loads(path.read_bytes())
        entry = table["records"][0]["timings"][0]
        for marker in (timing.IDENTITY_PREFIX, timing.LINK_PREFIX):
            with self.subTest(marker=marker):
                # Only this opaque 32-byte digest contains the second prefix.
                raw = marker.ljust(32, b"!")
                entry.pop("single", None)
                entry.pop("four", None)
                entry["worker_unavailable_sha256"] = raw.hex()
                path.write_bytes(_json(table))
                self.args.timing_sha256 = digest(path)
                pins, staged, data, _, linked, pulp, dawn = self.linked_fixture()
                self.assertIn(raw, linked)
                self.assertEqual(linked.count(marker), 2)
                self.verify_image(arm64_macho(linked), data,
                                  pins, staged, pulp, dawn)
                for image in (arm64_macho(linked, marker), arm64_macho(linked, prefix=marker)):
                    with self.assertRaisesRegex(ValueError, "ambiguous"):
                        self.verify_image(image, data, pins, staged, pulp, dawn)

    def test_raw_marker_wrong_segment_and_overlapping_signature_are_rejected(self):
        pins, staged, timing_bytes, identity, linked, pulp, dawn = self.linked_fixture()
        real = arm64_macho(linked)
        def modified(offset, fmt, value):
            data = bytearray(real)
            struct.pack_into(fmt, data, offset, value)
            return data

        # A signature range starting inside the last few bytes must not
        # make those bytes eligible as linked timing data.
        signed = bytearray(real[:184] + struct.pack("<4I", 0x1d, 16, len(real) + 8, 8) + linked)
        struct.pack_into("<II", signed, 16, 2, 168)
        struct.pack_into("<Q", signed, 80, len(signed))
        struct.pack_into("<Q", signed, 136, 0x100000000 + 200)
        struct.pack_into("<I", signed, 152, 200)
        for label, image in {
            "arbitrary bytes": b"fixture" + identity + b"\0",
            "unmapped duplicate": real + identity + b"\0",
            "wrong segment": modified(40, "<16s", b"__TEXT"),
            "wrong section type": modified(168, "<I", 1),
            "incorrect mapping": modified(136, "<Q", 0x100000000 + 185),
            "overlapping signature": signed,
        }.items():
            with self.subTest(label=label), self.assertRaises(ValueError):
                self.verify_image(image, timing_bytes, pins, staged, pulp, dawn)

    def test_withdrawal_rejects_a_stranded_marker_without_a_section(self):
        *_, identity, linked, pulp, dawn = self.linked_fixture()
        binary = self.root / "stranded"
        binary.write_bytes(arm64_macho(None, identity + b"\0"))
        with binary.open("rb") as source, self.assertRaisesRegex(ValueError, "withdrawn"):
            timing.executable_identity(source, None)

    def test_re_pinned_manifest_rejects_stale_numeric_rows(self):
        pins, staged, old_timing, identity, linked, pulp, dawn = self.linked_fixture()
        changed = json.loads(old_timing)
        changed["records"][0]["timings"][0]["single"]["shortest_outer_gap_ns"] += 1
        new_timing = _json(changed)
        with self.assertRaisesRegex(ValueError, "mismatched timing rows"):
            self.verify_image(arm64_macho(linked), new_timing,
                              pins, staged, pulp, dawn)

    def test_missing_linked_section_is_rejected(self):
        pins, staged, timing_bytes, identity, linked, pulp, dawn = self.linked_fixture()
        with self.assertRaisesRegex(ValueError, "mismatched timing rows"):
            self.verify_image(arm64_macho(), timing_bytes,
                              pins, staged, pulp, dawn)

    def test_input_replacement_and_record_changes_are_detected(self):
        self.invoke("generate")
        for path in (Path(self.args.calibration), Path(self.args.timing),
                     self.stage / records.RESOURCE_NAME / LITE, self.stage / records.HEADER_NAME):
            data = path.read_bytes()
            path.write_bytes(data + b" ")
            for mode in ("audit", "generate"):
                with self.subTest(path=path.name, mode=mode), self.assertRaises(ValueError):
                    self.invoke(mode)
            path.write_bytes(data)
        self.invoke()

    def test_symlinks_are_never_accepted_or_written_through(self):
        self.invoke("generate")
        for path in (self.table, Path(self.args.timing), Path(self.args.calibration),
                     self.stage / records.RESOURCE_NAME / LITE):
            data = path.read_bytes()
            orig = path.with_name("saved-" + path.name)
            path.rename(orig)
            path.symlink_to(orig)
            for mode in ("audit", "generate"):
                with self.subTest(path=path.name, mode=mode), self.assertRaises((ValueError, OSError)):
                    self.invoke(mode)
            self.assertEqual(orig.read_bytes(), data)
            path.unlink()
            orig.rename(path)
        self.invoke()

    def test_stage_may_not_supply_its_own_approval(self):
        copied = self.stage / "timing.json"
        shutil.copyfile(self.args.timing, copied)
        with self.assertRaisesRegex(ValueError, "outside"):
            self.invoke("generate", timing=str(copied))

    def test_case_folded_stage_alias_is_not_an_external_approval(self):
        alias = self.root / "Stage" / "timing.json"
        shutil.copyfile(self.args.timing, self.stage / "timing.json")

        real_open = records.os.open

        def open_case_folded(path, flags, *args, **kwargs):
            if path == "Stage":
                path = "stage"
            return real_open(path, flags, *args, **kwargs)

        rejected_fds = []

        def exact_name(fd, name):
            if name == "Stage":
                rejected_fds.append(fd)
                raise ValueError("filename case mismatch: Stage")

        with mock.patch.object(records.os, "open", side_effect=open_case_folded), \
             mock.patch.object(records, "check_exact_name", side_effect=exact_name):
            with self.assertRaisesRegex(ValueError, "case mismatch"):
                self.invoke("generate", timing=str(alias))
        self.assertEqual(len(rejected_fds), 1)
        with self.assertRaises(OSError):
            os.fstat(rejected_fds[0])
        if sys.platform == "darwin" and alias.exists():
            with self.assertRaisesRegex(ValueError, "case mismatch"):
                self.invoke("generate", timing=str(alias))

    def test_timing_approval_is_recorded_and_retirement_rejects_withdrawal_or_rotation(self):
        self.invoke("generate")
        contents = self.root / "Retired.app" / "Contents"
        pins = [f"{name}:{pin}" for name, pin in records.approval_pins(
            Path(self.args.calibration).read_bytes(), SDK, PROVIDER).items()]
        records.audit(argparse.Namespace(
            output=str(self.stage), bundle_contents=str(contents), pin=pins), populate=True)
        binary = contents / "MacOS" / "Fixture"
        binary.parent.mkdir()
        # Pulp places the shared Vellum provider next to the executable.
        (binary.parent / "libvellum-skia-dawn-provider-arm64.dylib").write_bytes(b"helper")
        _, _, _, marker, linked, _, _ = self.linked_fixture()
        binary.write_bytes(arm64_macho(linked))
        timing.check_bundle(contents, marker, linked=linked)
        timing.check_bundle(contents, marker, linked=linked, retired=True)
        argv = ["stage_a2_timing.py", "audit-retired", "--bundle-contents", str(contents)]
        for key, value in vars(self.args).items():
            if key != "mode":
                argv.extend(["--" + key.replace("_", "-"), value])
        with mock.patch.object(sys, "argv", argv):
            timing.main()
        extra = binary.parent / "libvellum-skia-dawn-provider-other.dylib"
        extra.write_bytes(b"second provider")
        with self.assertRaisesRegex(ValueError, "ambiguous Vellum provider"):
            timing.check_bundle(contents, marker)
        extra.unlink()
        extra.symlink_to(binary)
        with self.assertRaisesRegex(ValueError, "ambiguous Vellum provider"):
            timing.check_bundle(contents, marker)
        extra.unlink()
        with self.assertRaisesRegex(ValueError, "withdrawn"):
            timing.check_bundle(contents, None, retired=True)
        rotated = Path(self.args.timing).read_bytes() + b"\n"
        Path(self.args.timing).write_bytes(rotated)
        self.args.timing_sha256 = hashlib.sha256(rotated).hexdigest()
        _, _, _, updated, new_link, _, _ = self.linked_fixture()
        self.assertNotEqual(updated, marker)
        # A failed rebuild may leave either a stale image or an old marker.
        for image in (binary.read_bytes(), arm64_macho(), arm64_macho(new_link, marker + b"\0")):
            binary.write_bytes(image)
            for retired in (True, False):
                with self.subTest(retired=retired), self.assertRaisesRegex(ValueError, "timing approval"):
                    timing.check_bundle(contents, updated, linked=new_link, retired=retired)
        binary.write_bytes(arm64_macho(new_link))
        timing.check_bundle(contents, updated, linked=new_link)
        binary.unlink()
        with self.assertRaisesRegex(ValueError, "exactly one"):
            timing.check_bundle(contents, updated, retired=True)

    def test_unrelated_universal_helper_is_retired_only_without_timing_evidence(self):
        _, _, _, identity, linked, _, _ = self.linked_fixture()
        contents = self.root / "Nested Helper.app" / "Contents"
        binary = contents / "MacOS" / "Helper"
        binary.parent.mkdir(parents=True)
        # A helper is outside the calibrated product set. It may have a fat
        # header, but a marker in any slice still indicates stale evidence.
        helper = bytes.fromhex("cafebabe00000002") + arm64_macho()
        binary.write_bytes(helper)
        timing.check_bundle(contents, identity, linked=linked, retired=True)
        with self.assertRaisesRegex(ValueError, "arm64 Mach-O"):
            timing.check_bundle(contents, identity, linked=linked)
        for marker in (timing.IDENTITY_PREFIX, b"T3K-A2-TIMING-LINK-v2", timing.LINK_MAGIC, b"__t3k_a2_timing"):
            with self.subTest(marker=marker), self.assertRaisesRegex(ValueError, "withdrawn"):
                binary.write_bytes(helper + marker)
                timing.check_bundle(contents, identity, linked=linked, retired=True)

    def test_python_free_opt_out_detects_timing_without_resource_directory(self):
        module = Path(__file__).resolve().parents[2] / "native/cmake/A2CalibrationResources.cmake"
        contents = self.root / "reused build" / "Retired.aaxplugin" / "Contents"
        binary = contents / "MacOS" / "Fixture"
        binary.parent.mkdir(parents=True)
        for flag, path in (("T3K_A2_OPT_OUT_BUNDLE_CONTENTS", contents),
                           ("T3K_A2_BUNDLE_ROOT", self.root / "reused build")):
            for marker in (b"", timing.IDENTITY_PREFIX, b"T3K-A2-TIMING-LINK-v2", timing.LINK_MAGIC, b"__t3k_a2_timing"):
                binary.write_bytes(b"\0\xff" + b"x" * 8192 + marker + b"\0")
                cmd = ["cmake", f"-D{flag}={path}", "-P", str(module)]
                result = subprocess.run(cmd, capture_output=True, text=True, timeout=30)
                with self.subTest(flag=flag, marker=marker):
                    if marker:
                        self.assertNotEqual(result.returncode, 0)
                        self.assertIn("withdrawn timing approval", result.stderr)
                    else:
                        self.assertEqual(result.returncode, 0, result.stderr)

    def test_cmake_rejects_zero_timing_digest_before_python_or_staging(self):
        script = self.root / "check.cmake"
        module = Path(__file__).resolve().parents[2] / "native/cmake/A2CalibrationResources.cmake"
        script.write_text(
            'cmake_minimum_required(VERSION 3.24)\n'
            'function(find_package)\n'
            '  message(FATAL_ERROR "unexpected Python discovery")\n'
            'endfunction()\n'
            'function(execute_process)\n'
            '  message(FATAL_ERROR "unexpected staging")\n'
            'endfunction()\n'
            f'include("{module}")\n')
        options = dict(self.options, Pulp_VERSION=SDK, T3K_A2_TIMING_MANIFEST_SHA256="0" * 64)
        result = subprocess.run(
            ["cmake", *(f"-D{k}={v}" for k, v in options.items()), "-P", script],
            cwd=self.root, capture_output=True, text=True, timeout=30,
        )
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("A2 timing SHA-256 must not be all zeros", result.stderr)
        self.assertFalse((self.root / "Tone3000A2Calibration").exists())

    def test_cmake_requires_paired_timing_inputs(self):
        script = self.root / "check.cmake"
        # CMake stages in a child process, so use the release that reviews this pair.
        self.options = fixtures(self.root / "v005 files", sdk=APPROVED_SDK_V005.sdk,
                                revision=APPROVED_SDK_V005.pulp)
        module = Path(__file__).resolve().parents[2] / "native/cmake/A2CalibrationResources.cmake"
        script.write_text('cmake_minimum_required(VERSION 3.24)\nset(T3K_BUILD_VERSION "0.0.5")\n'
                          f'set(Pulp_VERSION "{APPROVED_SDK_V005.sdk}")\n'
                          f'include("{module}")\n')
        for omit in ("T3K_A2_TIMING_MANIFEST", "T3K_A2_TIMING_MANIFEST_SHA256",
                     "T3K_A2_CALIBRATION_MANIFEST", None):
            args = [f"-D{k}={v}" for k, v in self.options.items() if k != omit]
            result = subprocess.run(["cmake", f"-DPython3_EXECUTABLE={sys.executable}", *args, "-P", script],
                                    cwd=self.root, capture_output=True, text=True, timeout=30)
            if omit:
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("A2 timing requires", result.stderr)
            else:
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertTrue((self.root / "Tone3000A2Calibration" / timing.TIMING_HEADER).is_file())

        short = dict(self.options)
        short["T3K_A2_TIMING_MANIFEST_SHA256"] = short["T3K_A2_TIMING_MANIFEST_SHA256"][:-1]
        result = subprocess.run(
            ["cmake", f"-DPython3_EXECUTABLE={sys.executable}",
             *(f"-D{k}={v}" for k, v in short.items()), "-P", script],
            cwd=self.root, capture_output=True, text=True, timeout=30,
        )
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("exactly 64 lowercase hexadecimal characters", result.stderr)

    def test_direct_timing_commands_refuse_pins_no_release_reviewed(self):
        # The stage and both manifests are intact. Only release eligibility differs.
        for mode in ("generate", "audit"):
            self.assertTrue(self.invoke(mode))
        with mock.patch.dict(records.RELEASE_A2_PAIRS, {"0.0.5": ("Mac15,14-26C91-lite.json",
                                                                  "Mac15,14-26C91-full.json")}, clear=True):
            for mode in ("generate", "audit"):
                with self.subTest(mode=mode), self.assertRaisesRegex(ValueError, "not a reviewed release pair"):
                    self.invoke(mode)

    def test_governed_incremental_build_checks_the_table_and_can_retire_it(self):
        wrapper = os.environ.get("T3K_GOVERNED_BUILD") or shutil.which("governed-build.sh")
        if not wrapper:
            self.skipTest("set T3K_GOVERNED_BUILD for the incremental CMake check")
        module = Path(__file__).resolve().parents[2] / "native/cmake/A2CalibrationResources.cmake"
        # CMake stages in a child process, so use the release that reviews this pair.
        self.options = fixtures(self.root / "v005 files", sdk=APPROVED_SDK_V005.sdk,
                                revision=APPROVED_SDK_V005.pulp)
        self.args.timing = str(self.options["T3K_A2_TIMING_MANIFEST"])
        # Compile an actual exclusion and a positive tier for the same key.
        # The header's static assertion binds both to the linked image.
        manifest_path = Path(self.args.timing)
        manifest = json.loads(manifest_path.read_bytes())
        first_record = min(manifest["records"], key=lambda row: row["filename"])
        first_record["timings"][0] = dict(sample_rate=44100, block_frames=32,
                                          worker_unavailable_sha256="bc" * 32)
        manifest_path.write_bytes(_json(manifest))
        self.options["T3K_A2_TIMING_MANIFEST_SHA256"] = digest(manifest_path)
        generated = self.root / "generated"
        generated.mkdir()
        (generated / timing.TIMING_HEADER).write_text("#error shadow timing table won the search order\n")
        (self.root / "CMakeLists.txt").write_text(
            f'cmake_minimum_required(VERSION 3.24)\nproject(TimingFixture LANGUAGES CXX)\n'
            'set(T3K_BUILD_VERSION "0.0.5")\n'
            f'set(Pulp_VERSION "{APPROVED_SDK_V005.sdk}")\ninclude("{module}")\n'
            'add_library(Fixture_Core STATIC main.cpp)\n'
            'target_compile_features(Fixture_Core PRIVATE cxx_std_23)\n'
            f'target_include_directories(Fixture_Core PRIVATE "{generated}")\n'
            'if(APPLE)\n'
            '  add_executable(Fixture_Standalone MACOSX_BUNDLE entry.cpp)\n'
            '  target_link_libraries(Fixture_Standalone PRIVATE Fixture_Core)\n'
            '  add_custom_command(TARGET Fixture_Standalone POST_BUILD COMMAND '
            '"${CMAKE_COMMAND}" -E touch "$<TARGET_FILE_DIR:Fixture_Standalone>/libvellum-skia-dawn-provider-test.dylib")\n'
            '  target_link_options(Fixture_Standalone PRIVATE -Wl,-dead_strip)\n'
            '  if(BUILD_AAX)\n'
            '    add_library(Fixture_AAX MODULE entry.cpp)\n'
            '    set_target_properties(Fixture_AAX PROPERTIES BUNDLE TRUE BUNDLE_EXTENSION aaxplugin)\n'
            '    target_link_libraries(Fixture_AAX PRIVATE Fixture_Core)\n'
            '  endif()\n'
            'endif()\n'
            't3k_add_a2_calibration_resources(Fixture)\n'
            'if(T3K_A2_TIMING_MANIFEST)\n'
            '  target_compile_definitions(Fixture_Core PRIVATE EXPECT_TIMING=1)\n'
            'endif()\n')
        (self.root / "main.cpp").write_text(
            '#if defined(EXPECT_TIMING) != defined(T3K_HAS_A2_MEASURED_TIMING_APPROVALS)\n'
            '#error timing macro mismatch\n#endif\n#ifdef EXPECT_TIMING\n'
            '#include T3K_A2_MEASURED_TIMING_HEADER\n'
            'static_assert(t3k::a2::a2MeasuredTimingApprovals.size() == 2);\n'
            'static_assert(t3k::a2::a2MeasuredTimingApprovals[0].timings[0].workerUnavailableSha256[31] == 0xbc);\n'
            'static_assert(t3k::a2::a2MeasuredTimingApprovals[1].timings[0].workerUnavailableSha256[31] == 0);\n#endif\n'
            'int fixture() { return 0; }\n')
        (self.root / "entry.cpp").write_text(
            'int fixture(); int main() { return fixture(); }\n')
        output = self.root / "build"
        def configure(options):
            subprocess.run(["cmake", "-S", self.root, "-B", output, "-G", "Ninja",
                            "-DCMAKE_BUILD_TYPE=Release", f"-DPython3_EXECUTABLE={sys.executable}",
                            *(f"-D{k}={v}" for k, v in options.items())], check=True,
                           capture_output=True, timeout=60)
        darwin = sys.platform == "darwin"

        def build(*targets):
            targets = targets or (("Fixture_Standalone",) if darwin else ("Fixture_Core",))
            return subprocess.run([wrapper, "cmake", "--build", output, "--target", *targets],
                                  text=True, capture_output=True, timeout=120,
                                  env=dict(os.environ, PULP_BUILD_CLASS="background",
                                           PULP_BUILD_JOBS="1", CMAKE_BUILD_PARALLEL_LEVEL="1"))
        configure(dict(self.options, BUILD_AAX="ON"))
        first = build("Fixture_Standalone", "Fixture_AAX") if darwin else build()
        self.assertEqual(first.returncode, 0, first.stdout + first.stderr)
        header = output / "Tone3000A2Calibration" / timing.TIMING_HEADER
        header.write_bytes(b"changed")
        rejected = build()
        self.assertNotEqual(rejected.returncode, 0)
        self.assertIn("header differs", rejected.stdout + rejected.stderr)
        withdrawn = dict(self.options, T3K_A2_TIMING_MANIFEST="", T3K_A2_TIMING_MANIFEST_SHA256="")
        if darwin:
            product = output / "Fixture_Standalone.app" / "Contents" / "MacOS" / "Fixture_Standalone"
            self.assertIn(timing.IDENTITY_PREFIX, product.read_bytes())
            configure(dict(self.options, BUILD_AAX="OFF"))
            retained = build()
            self.assertEqual(retained.returncode, 0, retained.stdout + retained.stderr)
            configure(dict(withdrawn, BUILD_AAX="OFF"))
            stale = build()
            self.assertNotEqual(stale.returncode, 0)
            self.assertIn("withdrawn timing approval", stale.stdout + stale.stderr)
            # Rebuild the previously omitted target with the approval disabled.
        configure(dict(withdrawn, BUILD_AAX="ON"))
        retired = build("Fixture_Standalone", "Fixture_AAX") if darwin else build()
        self.assertEqual(retired.returncode, 0, retired.stdout + retired.stderr)
        if darwin:
            self.assertNotIn(timing.IDENTITY_PREFIX, product.read_bytes())
        configure(self.options)
        restored = build()
        self.assertEqual(restored.returncode, 0, restored.stdout + restored.stderr)
        if darwin:
            # Remove only the staged records. The now-disabled AAX still
            # has an approved table after a full opt-out.
            configure(dict(self.options, BUILD_AAX="ON"))
            enabled = build("Fixture_AAX")
            self.assertEqual(enabled.returncode, 0, enabled.stdout + enabled.stderr)
            for suffix in ("Standalone.app", "AAX.aaxplugin"):
                contents = output / ("Fixture_" + suffix) / "Contents"
                shutil.rmtree(contents / "Resources" / records.RESOURCE_NAME)
            product.unlink()  # Only the omitted AAX can account for a rejection.
            configure(dict({name: "" for name in self.options}, BUILD_AAX="OFF"))
            stale = build()
            self.assertNotEqual(stale.returncode, 0, stale.stdout + stale.stderr)
            self.assertIn("withdrawn timing approval", stale.stdout + stale.stderr)
            shutil.rmtree(output / "Fixture_AAX.aaxplugin")
            clean = build()
            self.assertEqual(clean.returncode, 0, clean.stdout + clean.stderr)


if __name__ == "__main__":
    unittest.main()
