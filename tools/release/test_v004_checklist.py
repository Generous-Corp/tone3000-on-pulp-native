"""Test the release checklist gate without invoking a real validator."""
from pathlib import Path
import json
import re
import subprocess
import tempfile
import unittest


CHECKLIST = Path(__file__).resolve().parents[2] / "docs/release-v0.0.4-checklist.md"
BUILD_ANCHORS = (
    "extract_v004_sdk", "sdk_provenance.py", "governed-build.sh", "cmake",
    "Pulp_DIR", "PULP_SDK", "build-v0.0.4", "SDK_EXTRACT_ROOT", "PULP_SOURCE",
    "T3K_CATALOG_CLIENT_ID", "AAX_SDK_DIR", "PULP_ENABLE_AAX", "T3K_AAX_PREVIEW",
    "T3K_REQUIRE_CATALOG_SIGN_IN", "T3K_BUILD_VERSION", "Tone3000Native_",
    "tar -", "tar xf", "tar xz", "tarfile.", "unpack_archive",
)


def check_evidence_only(text):
    # Allow the quoted receipt arguments, not a new extraction or build step.
    text = text.replace("export PULP_SOURCE PULP_SOURCE_SHA PULP_SDK_VERSION\n", "")
    for variable in ("PULP_SDK", "PULP_SOURCE", "PULP_SDK_VERSION", "PULP_SDK_ARCHIVE", "PULP_SOURCE_SHA",
                     "APPROVED_PULP_SDK_ARCHIVE_SHA256"):
        text = text.replace(f'"${variable}"', "")
    text = text.casefold()
    for anchor in BUILD_ANCHORS:
        if anchor.casefold() in text:
            raise ValueError(f"unexpected build procedure: {anchor}")


class Checklist(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)

    def test_real_entry_points_construct_their_argument_parsers(self):
        import sys
        for name in ("verify_sdk_v004", "stage_v004", "validate_v004", "verify_v004_publication"):
            with self.subTest(name=name):
                result = subprocess.run([sys.executable, "-E", "-s", "-B", str(Path(__file__).with_name(name + ".py")),
                                         "--help"], text=True, capture_output=True, check=False)
                self.assertEqual(result.returncode, 0, result.stderr)
                if name == "verify_v004_publication":
                    self.assertIn("--a2-cpu-check-sha256", result.stdout)
                    self.assertNotIn("--a2-timing-manifest-sha256", result.stdout)
                    successor = subprocess.run(
                        [*result.args[:-1], "--release-version", "0.0.5", "--help"],
                        text=True, capture_output=True, check=False)
                    self.assertEqual(successor.returncode, 0, successor.stderr)
                    for option in ("--a2-timing-manifest-sha256", "--a2-calibration-receipt-sha256",
                                   "--a2-lite-collection-sha256", "--a2-full-collection-sha256"):
                        self.assertIn(option, successor.stdout)
                        self.assertNotIn(option, result.stdout)
                elif name == "validate_v004":
                    self.assertIn("--a2-timing-manifest-sha256", result.stdout)
                    self.assertIn("--a2-calibration-receipt-sha256", result.stdout)
                    self.assertNotIn("--a2-cpu-check-sha256", result.stdout)
                elif name == "stage_v004":
                    for flag in ("--a2-timing-manifest", "--a2-timing-manifest-sha256",
                                 "--a2-calibration-manifest", "--a2-calibration-manifest-sha256",
                                 "--a2-calibration-provider-build"):
                        self.assertRegex(result.stdout, rf"(?<![\w-]){flag}(?![\w-])")
                    self.assertNotIn("--a2-calibration-receipt-sha256", result.stdout)
                elif name == "verify_sdk_v004":
                    self.assertNotIn("--a2-timing-manifest-sha256", result.stdout)

    def test_publication_reuses_approved_evidence(self):
        validation, publication = CHECKLIST.read_text().split("## Publication gate")
        for option in ("report", "report-sha256", "check-sha256"):
            variable = "APPROVED_A2_CPU_" + option.upper().replace("-", "_")
            self.assertEqual(publication.count(f'--a2-cpu-{option} "${variable}"'), 1)
        for variable in ("APPROVED_A2_CPU_REPORT_SHA256", "APPROVED_A2_CPU_CHECK_SHA256"):
            self.assertIn(f"`{variable}`", validation)
        # This version runs A2 on the CPU, so neither command takes A2 GPU evidence.
        for text in (validation, publication):
            self.assertNotRegex(text, "--a2-(calibration|timing)")

    def test_publication_command_arguments_and_exit_status(self):
        publication = CHECKLIST.read_text().split("## Publication gate", 1)[1]
        command, = re.findall(r"^```sh\n(.*?)^```$", publication, re.M | re.S)
        # Only the recording stub is on PATH. The checkout is absent from cwd.
        recorder = self.root / "python3"
        recorder.write_text('#!/bin/sh\nprintf "%s\\0" "$@" >> recorded\nexit "$RC"\n')
        recorder.chmod(0o755)
        recorded = self.root / "recorded"
        arguments = (
            ("--receipt", "APPROVED_RECEIPT", "/approved files/installer receipt.json"),
            ("--receipt-sha256", "APPROVED_RECEIPT_SHA256", "a" * 64),
            ("--a2-cpu-report", "APPROVED_A2_CPU_REPORT", "/approved files/cpu report.json"),
            ("--a2-cpu-report-sha256", "APPROVED_A2_CPU_REPORT_SHA256", "b" * 64),
            ("--a2-cpu-check-sha256", "APPROVED_A2_CPU_CHECK_SHA256", "c" * 64),
            ("--live-collection", "LIVE_COLLECTION", "/approved files/live collection.json"),
            ("--live-collection-sha256", "LIVE_COLLECTION_SHA256", "d" * 64),
            ("--release-id", "RELEASE_ID", "34"),
            ("--package-id", "PACKAGE_ASSET_ID", "35"),
            ("--checksum-id", "CHECKSUM_ASSET_ID", "36"),
        )
        env = {"PATH": str(self.root), **{name: value for _, name, value in arguments}}
        for phase in ("draft", "public"):
            expected = ["-B", "tools/release/verify_v004_publication.py", "--phase", phase]
            expected.extend(arg for flag, _, value in arguments for arg in (flag, value))
            for code in (0, 37):
                with self.subTest(phase=phase, code=code):
                    recorded.unlink(missing_ok=True)
                    result = subprocess.run(["/bin/sh", "-c", command], cwd=self.root,
                                            env=dict(env, PHASE=phase, RC=str(code)),
                                            capture_output=True, timeout=15)
                    self.assertEqual(result.returncode, code, result.stderr)
                    self.assertEqual(recorded.read_bytes(), ("\0".join(expected) + "\0").encode())

    def test_requires_separate_build_evidence(self):
        text = CHECKLIST.read_text()
        self.assertIn("Stop here if the build receipt", text)
        self.assertIn("Reject any unverified dependency or path", text)
        check_evidence_only(text)
        for anchor in (*BUILD_ANCHORS, 'tar -xf "$PULP_SDK_ARCHIVE"'):
            with self.subTest(anchor=anchor), self.assertRaises(ValueError):
                check_evidence_only(text + "\n" + anchor)

    def test_apple_only_checks_are_separate_from_retail_aax(self):
        text = CHECKLIST.read_text()
        payload, hosts = text.split("## Live host receipts", 1)
        items = [" ".join(item.split()) for item in payload.split("- [ ] ")]

        def item_with(term):
            matches = [item for item in items if term in item]
            self.assertEqual(len(matches), 1, f"expected one checklist item for {term}")
            return matches[0]

        apple = item_with("Apple-only AAX")
        self.assertIn("without Fusion", apple)
        self.assertIn("--inspect-only", apple)
        self.assertIn("no release receipt", apple)
        self.assertNotIn("wraptool", apple)
        default = item_with("default no-Fusion TONE3000")
        self.assertIn(
            "read-only PACE verification result on both the staged bundle and the expanded installer payload",
            default,
        )
        wrapped = item_with("wraptool")
        self.assertIn("For a PACE-wrapped AAX", wrapped)
        self.assertIn('wraptool verify --in "$AAX_BUNDLE"', wrapped)
        self.assertIn("codesign --verify --deep --strict", payload)
        self.assertIn("AAX Validator", payload)
        self.assertIn("PACE-signed AAX in Pro Tools", hosts)

    def test_preflight_pins_log_and_exit_status(self):
        preflight, _ = re.findall(r"```bash\n(.*?)```", CHECKLIST.read_text(), re.S)
        args = (("--source", "SOURCE_SHA"), ("--pulp", "PULP_SOURCE_SHA"), ("--pulp-source", "PULP_SOURCE"),
                ("--sdk", "PULP_SDK_VERSION"), ("--sdk-prefix", "PULP_SDK"),
                ("--sdk-archive", "PULP_SDK_ARCHIVE"), ("--sdk-archive-sha256", "APPROVED_PULP_SDK_ARCHIVE_SHA256"),
                ("--vellum-version", "VELLUM_VERSION"), ("--vellum-archive", "VELLUM_SDK_ARCHIVE"),
                ("--vellum-archive-sha256", "APPROVED_VELLUM_ARCHIVE_SHA256"))
        env = {"PATH": "/usr/bin:/bin", **{name: f"test {name}" for _, name in args}}
        verifier = self.root / "tools/release/verify_sdk_v004.py"
        verifier.parent.mkdir(parents=True)
        verifier.write_text("import json, os, sys\nprint(json.dumps(sys.argv[1:]))\nsys.exit(int(os.environ['RC']))")
        for code in (0, 1):
            log = self.root / f"check {code}.log"
            current = dict(env, RC=str(code), SDK_PREFLIGHT_LOG=str(log))
            result = subprocess.run(["bash", "-c", preflight], cwd=self.root, env=current, timeout=15)
            self.assertEqual(result.returncode, code)
            self.assertEqual(json.loads(log.read_bytes()), [v for flag, name in args for v in (flag, env[name])])
            old = log.read_bytes()
            rerun = subprocess.run(["bash", "-c", preflight], cwd=self.root, env=current,
                                   capture_output=True, timeout=15)
            self.assertNotEqual(rerun.returncode, 0)
            self.assertEqual(log.read_bytes(), old)

    def test_checklist_stops_on_zero_or_failing_tests(self):
        text = CHECKLIST.read_text()
        check_evidence_only(text)
        _, validate = re.findall(r"```bash\n(.*?)```", text, re.S)
        subprocess.run(["bash", "-n"], input=validate, text=True, check=True)
        tools = self.root / "tools/release"
        tools.mkdir(parents=True)
        validator = tools / "validate-v004.sh"
        validator.write_text('#!/bin/bash\nprintf "%s\\0" "$@" >> reached-validator\n')
        validator.chmod(0o755)
        good = "import unittest\nclass Sample(unittest.TestCase):\n    def test_gate(self): pass\n"
        bad_cases = {
            "empty": "",
            "failure": good.replace("pass", "self.fail()"),
            "skip": good.replace("pass", 'self.skipTest("skipped")'),
            "import exit": "import sys\nsys.exit(0)\n",
            "load exit": good + "def load_tests(*args): raise SystemExit(0)\n",
            "expected failure": good.replace("    def test_gate", "    @unittest.expectedFailure\n    def test_gate")
                                    .replace("pass", "self.fail()"),
        }
        # Run the actual Bash gate with a sentinel validator, never the signing tools.
        arguments = (
            ("--package-sha256", "STAPLED_PACKAGE_SHA256"),
            ("--source", "SOURCE_SHA"), ("--sdk", "PULP_SDK_VERSION"),
            ("--sdk-archive-sha256", "APPROVED_PULP_SDK_ARCHIVE_SHA256"),
            ("--sdk-archive", "PULP_SDK_ARCHIVE"), ("--vellum-version", "VELLUM_VERSION"),
            ("--vellum-archive-sha256", "APPROVED_VELLUM_ARCHIVE_SHA256"),
            ("--vellum-archive", "VELLUM_SDK_ARCHIVE"),
            ("--pulp", "PULP_SOURCE_SHA"), ("--team", "APPLE_TEAM_ID"),
        )
        env = {"PATH": "/usr/bin:/bin", "PKG": "/test dir/installer.pkg"}
        expected = [env["PKG"]]
        for flag, variable in arguments:
            env[variable] = f"test {variable}"
            expected.extend((flag, env[variable]))
        reached = self.root / "reached-validator"
        suites = ("test_validate_v004.py", "test_verify_sdk_v004.py", "test_stage_v004.py",
                  "test_stage_a2_calibration.py", "test_stage_a2_timing.py", "test_a2_measured_timing.py",
                  "test_verify_v004_publication.py")
        for suite in suites:
            for label, test in {**bad_cases, "pass": good}.items():
                with self.subTest(suite=suite, case=label):
                    reached.unlink(missing_ok=True)
                    for filename in suites:
                        (tools / filename).write_text(test if suite == filename else good)
                    result = subprocess.run(["bash", "-c", validate], cwd=self.root, env=env,
                                            capture_output=True, timeout=15)
                    self.assertEqual(label == "pass", result.returncode == 0, result.stderr)
                    self.assertEqual(label == "pass", reached.exists())
                    if label == "pass":
                        self.assertEqual(reached.read_bytes(), ("\0".join(expected) + "\0").encode())


if __name__ == "__main__":
    unittest.main()
