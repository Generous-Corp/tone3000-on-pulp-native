"""Verify the release ledger's revision-bound A2 source evidence."""

import pathlib
import subprocess
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
REVISION = "f476168535e338b0d624845b0cec4ae95c1a4986"


class GpuReleaseLedgerEvidenceTest(unittest.TestCase):
    def test_a2_excerpt_includes_admission_checks_and_matches_source(self):
        ledger = (ROOT / "docs/gpu-release-goal-status.md").read_text()
        excerpt = ledger.split("```cpp\n", 1)[1].split("\n```", 1)[0]
        if subprocess.run(
            ["git", "cat-file", "-e", f"{REVISION}^{{commit}}"],
            cwd=ROOT, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        ).returncode:
            self.skipTest("pinned revision unavailable in shallow checkout")
        source = subprocess.check_output(
            ["git", "show", f"{REVISION}:native/src/A2Host.hpp"],
            cwd=ROOT, text=True,
        ).splitlines()
        self.assertEqual(excerpt, "\n".join(source[182:204]))
        self.assertIn("if (!selected) return refuse", excerpt)
        self.assertIn('if (!selected.timing.applyTo(setup)) return refuse("no_callback_timing")', excerpt)


if __name__ == "__main__":
    unittest.main()
