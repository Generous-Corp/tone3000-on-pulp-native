"""Synthetic input and build checks. No calibration measurements are authorized here."""
import argparse
import contextlib
import hashlib
import io
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

import stage_a2_calibration as records
import stage_a2_timing as timing
from test_a2_measured_timing import _json, _manifest, SDK, PROVIDER, LITE


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def fixtures(directory, sdk=SDK, provider=PROVIDER):
    directory.mkdir()
    raw, table = _manifest()
    table.update(sdk_version=sdk, provider_build=provider)
    calibration = dict(table, records=[dict(filename=name, sha256=hashlib.sha256(data).hexdigest())
                                       for name, data in raw.items()])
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
        temp = tempfile.TemporaryDirectory(prefix=".timing-stage-", dir=Path(__file__).resolve().parent)
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.options = fixtures(self.root / "approved files")
        self.stage = self.root / "stage"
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
                sdk_version=SDK, provider_build=PROVIDER, output=str(self.stage)))

    def invoke(self, mode="audit", **changed):
        args = vars(self.args).copy()
        args.update(mode=mode, **changed)
        return timing.stage_timing(argparse.Namespace(**args))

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
        marker = self.invoke()
        binary.write_bytes(b"test" + marker + b"\0")
        timing.check_bundle(contents, marker)
        timing.check_bundle(contents, marker, retired=True)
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
        updated = self.invoke("generate", timing_sha256=hashlib.sha256(rotated).hexdigest())
        self.assertNotEqual(updated, marker)
        # A newly generated header cannot update an executable left by a
        # failed build. Also reject a retained identity alongside a new one.
        for image in (binary.read_bytes(), b"test", updated + b"\0" + marker + b"\0"):
            binary.write_bytes(image)
            for retired in (True, False):
                with self.subTest(retired=retired), self.assertRaisesRegex(ValueError, "timing approval"):
                    timing.check_bundle(contents, updated, retired=retired)
        binary.write_bytes(updated + b"\0")
        timing.check_bundle(contents, updated)
        binary.unlink()
        with self.assertRaisesRegex(ValueError, "exactly one"):
            timing.check_bundle(contents, updated, retired=True)

    def test_cmake_requires_paired_timing_inputs(self):
        script = self.root / "check.cmake"
        module = Path(__file__).resolve().parents[2] / "native/cmake/A2CalibrationResources.cmake"
        script.write_text(f'cmake_minimum_required(VERSION 3.24)\nset(Pulp_VERSION "{SDK}")\n'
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

    def test_governed_incremental_build_checks_the_table_and_can_retire_it(self):
        wrapper = os.environ.get("T3K_GOVERNED_BUILD") or shutil.which("governed-build.sh")
        if not wrapper:
            self.skipTest("set T3K_GOVERNED_BUILD for the incremental CMake check")
        module = Path(__file__).resolve().parents[2] / "native/cmake/A2CalibrationResources.cmake"
        generated = self.root / "generated"
        generated.mkdir()
        (generated / timing.TIMING_HEADER).write_text("#error shadow timing table won the search order\n")
        (self.root / "CMakeLists.txt").write_text(
            f'cmake_minimum_required(VERSION 3.24)\nproject(TimingFixture LANGUAGES CXX)\n'
            f'set(Pulp_VERSION "{SDK}")\ninclude("{module}")\n'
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
            'static_assert(t3k::a2::a2MeasuredTimingApprovals.size() == 2);\n#endif\n'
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


if __name__ == "__main__":
    unittest.main()
