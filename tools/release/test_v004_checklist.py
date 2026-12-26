"""Test the release checklist gate without invoking a real validator."""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest


CHECKLIST = Path(__file__).resolve().parents[2] / "docs/release-v0.0.4-checklist.md"


class Checklist(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)

    def test_requires_separate_build_evidence(self):
        text = CHECKLIST.read_text()
        self.assertIn("Stop here if the build receipt", text)
        self.assertIn("Reject any unverified dependency or path", text)
        self.assertNotRegex(text, r"extract_v004_sdk|sdk_provenance[.]py|cmake -S|CMAKE_PREFIX_PATH")

    def test_checklist_stops_on_zero_or_failing_tests(self):
        validate, = re.findall(r"```bash\n(.*?)```", CHECKLIST.read_text(), re.S)
        subprocess.run(["bash", "-n"], input=validate, text=True, check=True)
        tools = self.root / "tools/release"
        tools.mkdir(parents=True)
        validator = tools / "validate-v004.sh"
        validator.write_text("#!/bin/bash\ntouch reached-validator\n")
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
        prefix, command, _ = validate.partition('\ntools/release/validate-v004.sh "$PKG"')
        self.assertTrue(command)
        reached = self.root / "reached-validator"
        suites = ("test_validate_v004.py", "test_stage_v004.py")
        for suite in suites:
            for label, test in {**bad_cases, "pass": good}.items():
                with self.subTest(suite=suite, case=label):
                    reached.unlink(missing_ok=True)
                    for filename in suites:
                        (tools / filename).write_text(test if suite == filename else good)
                    result = subprocess.run(["bash", "-c", prefix + "\ntools/release/validate-v004.sh"],
                                            cwd=self.root, capture_output=True, timeout=15)
                    self.assertEqual(label == "pass", result.returncode == 0, result.stderr)
                    self.assertEqual(label == "pass", reached.exists())


if __name__ == "__main__":
    unittest.main()
