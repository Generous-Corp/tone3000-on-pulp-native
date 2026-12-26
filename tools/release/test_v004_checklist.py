"""Test the release checklist gate without invoking a real validator."""
from pathlib import Path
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
    for variable in ("PULP_SDK_VERSION", "PULP_SDK_ARCHIVE", "PULP_SOURCE_SHA",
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

    def test_requires_separate_build_evidence(self):
        text = CHECKLIST.read_text()
        self.assertIn("Stop here if the build receipt", text)
        self.assertIn("Reject any unverified dependency or path", text)
        check_evidence_only(text)
        for anchor in (*BUILD_ANCHORS, 'tar -xf "$PULP_SDK_ARCHIVE"'):
            with self.subTest(anchor=anchor), self.assertRaises(ValueError):
                check_evidence_only(text + "\n" + anchor)

    def test_checklist_stops_on_zero_or_failing_tests(self):
        text = CHECKLIST.read_text()
        check_evidence_only(text)
        validate, = re.findall(r"```bash\n(.*?)```", text, re.S)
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
        suites = ("test_validate_v004.py", "test_stage_v004.py", "test_verify_v004_publication.py")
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
