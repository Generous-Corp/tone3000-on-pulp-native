"""Prove the checklist cannot silently configure against a different SDK."""

import hashlib
import io
import json
from pathlib import Path
import re
import subprocess
import sys
import tarfile
import tempfile
import unittest


TOOL = Path(__file__).with_name("extract_v004_sdk.py")
CHECKLIST = TOOL.parents[2] / "docs/release-v0.0.4-checklist.md"
COMMIT = "a" * 40
MANIFEST = "f" * 64


class Preflight(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        self.sdk = self.root / "pulp-sdk"
        self.config = self.sdk / "lib/cmake/Pulp/PulpConfig.cmake"
        self.config.parent.mkdir(parents=True)
        self.config.write_bytes(b"# Pulp config\n")
        self.archive = self.root / "pulp.tar.gz"
        self.vellum = self.root / "vellum.tar.gz"
        self.vellum.write_bytes(b"fixture")
        self.digest = hashlib.sha256(self.vellum.read_bytes()).hexdigest()
        self.marker = self.sdk / "sdk-provenance.json"
        self.marker.write_text(json.dumps(dict(
            schema="pulp.sdk-provenance.v1", kind="release", sdk_version="1.313.0",
            source_git_ref="v1.313.0", source_git_sha=COMMIT, source_git_dirty=False,
            distribution_eligible=True, ui_from_vellum=True, profile="official-release",
            build_profile="release", platform="darwin-arm64",
            features=dict(audio_probes=False, bridge_exec=False, tracing=False))))
        self.record = self.sdk / "share/pulp/vellum-sdk/0.2.13/pulp-vellum-provenance.json"
        self.record.parent.mkdir(parents=True)
        self.record.write_text(json.dumps(dict(
            schema="pulp.vellum-sdk-provenance.v1", source="pinned-release", verified=True,
            tag="v0.2.13", version="0.2.13", archive_sha256=self.digest, manifest_sha256=MANIFEST)))
        self.lock = self.root / "pulp.lock"
        self.lock.write_text(json.dumps({"vellum": {"tag": "v0.2.13", "sdk": {
            "darwin-arm64": {"digest": self.digest, "manifest_digest": MANIFEST}}}}))

    def invoke(self, *, ok=False, extra=None, pulp_pin=None, vellum_pin=None, version="1.313.0"):
        with tarfile.open(self.archive, "w:gz") as archive:
            archive.add(self.sdk, arcname="pulp-sdk")
            if extra:
                archive.addfile(extra, io.BytesIO(b""))
        output = Path(tempfile.mkdtemp(dir=self.root))
        pin = pulp_pin or hashlib.sha256(self.archive.read_bytes()).hexdigest()
        result = subprocess.run([sys.executable, "-B", TOOL, output, self.archive, pin, self.vellum,
                                 vellum_pin or self.digest, self.root, COMMIT, version, "0.2.13"],
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=15)
        self.assertEqual(ok, result.returncode == 0, result.stdout)
        return output

    def test_extract_exact_bytes_and_permissions(self):
        self.config.chmod(0o600)
        output = self.invoke(ok=True)
        copy = output / self.config.relative_to(self.root)
        self.assertEqual(copy.read_bytes(), self.config.read_bytes())
        self.assertEqual(copy.stat().st_mode & 0o777, 0o600)

    def test_hashes_and_held_versions_fail_before_writing(self):
        for options in (dict(pulp_pin="0" * 64), dict(vellum_pin="0" * 64),
                        dict(version="1.312.0"), dict(version="1.0313.0")):
            with self.subTest(options=options):
                self.assertEqual(list(self.invoke(**options).iterdir()), [])

    def test_links_traversal_and_duplicate_members_fail_before_writing(self):
        for name, kind in (("pulp-sdk/../../outside", tarfile.REGTYPE),
                           ("pulp-sdk", tarfile.SYMTYPE),
                           ("pulp-sdk/lib/cmake/Pulp/other.cmake", tarfile.SYMTYPE),
                           ("pulp-sdk/share/pulp/redirect", tarfile.LNKTYPE),
                           ("pulp-sdk/sdk-provenance.json", tarfile.REGTYPE)):
            extra = tarfile.TarInfo(name)
            extra.type = kind
            extra.linkname = str(self.root / "outside") if kind != tarfile.REGTYPE else ""
            with self.subTest(name=name):
                self.assertEqual(list(self.invoke(extra=extra).iterdir()), [])

    def test_additional_vellum_versions_including_hidden_directories(self):
        for other in ("0.2.12", ".stale"):
            path = self.record.parent.parent / other
            path.mkdir()
            self.invoke()
            path.rmdir()

    def test_wrong_types_duplicate_fields_partial_and_multiple_objects(self):
        for path, field in ((self.marker, "distribution_eligible"), (self.record, "verified")):
            original = path.read_text()
            for invalid in (original + " invalid", original + original, "[]", "true",
                            original.replace("true", '"true"'), original.replace("true", "1"),
                            '{"' + field + '":false,' + original[1:]):
                path.write_text(invalid)
                self.invoke()
            path.write_text(original)

    def test_invalid_digest_and_wrong_sdk_identity(self):
        for path, key, value in ((self.record, "archive_sha256", "b" * 64),
                                 (self.record, "manifest_sha256", MANIFEST + "\n"),
                                 (self.record, "version", "0.2.12"),
                                 (self.marker, "source_git_sha", "b" * 40),
                                 (self.marker, "source_git_dirty", 0),
                                 (self.marker, "ui_from_vellum", False),
                                 (self.marker, "features", {"audio_probes": True}),
                                 (self.marker, "profile", "development")):
            original = path.read_text()
            path.write_text(json.dumps({**json.loads(original), key: value}))
            self.invoke()
            path.write_text(original)

    def test_checklist_stops_on_zero_or_failing_tests(self):
        build, validate = re.findall(r"```bash\n(.*?)```", CHECKLIST.read_text(), re.S)
        for script in (build, validate):
            subprocess.run(["bash", "-n"], input=script, text=True, check=True)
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
