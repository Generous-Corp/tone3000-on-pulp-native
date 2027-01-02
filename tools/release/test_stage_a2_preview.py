"""Negative controls for the three-record v0.0.5 preview stager."""

import argparse
import hashlib
import json
from pathlib import Path
import shutil
import tempfile
from types import SimpleNamespace
import unittest

import stage_a2_preview as preview


class PreviewStageTest(unittest.TestCase):
    source = None
    work_root = None

    def setUp(self):
        self.scratch = tempfile.TemporaryDirectory(prefix="preview-stage-", dir=self.work_root)
        self.addCleanup(self.scratch.cleanup)
        self.root = Path(self.scratch.name)
        self.inputs = self.root / "inputs"
        self.inputs.mkdir()
        for name in ("manifest.json", *preview.EXPECTED_PINS):
            shutil.copyfile(self.source / name, self.inputs / name)
        self.manifest_sha = hashlib.sha256((self.inputs / "manifest.json").read_bytes()).hexdigest()
        self.output = self.root / "generated"
        self.args = SimpleNamespace(manifest=str(self.inputs / "manifest.json"),
                                    manifest_sha256=self.manifest_sha, sdk_version="1.333.0",
                                    provider_build="vellum-sdk-0.2.16:libvellum-skia-dawn-provider-2c1717bf17ee",
                                    output=str(self.output), bundle_contents=None)

    def pins(self):
        return preview.read_manifest(self.args.manifest, self.args.manifest_sha256,
                                     self.args.sdk_version, self.args.provider_build)

    def rewrite_manifest(self, change):
        value = json.loads((self.inputs / "manifest.json").read_bytes())
        change(value)
        (self.inputs / "manifest.json").write_text(json.dumps(value, separators=(",", ":")))
        self.args.manifest_sha256 = hashlib.sha256((self.inputs / "manifest.json").read_bytes()).hexdigest()

    def test_exact_stage_and_identity(self):
        pins = self.pins()
        self.assertEqual(pins, preview.EXPECTED_PINS)
        preview.stage(self.args, pins)
        with preview.open_directory(self.output / preview.RESOURCE) as directory:
            preview.inspect(directory, pins)
        self.assertEqual((self.output / preview.IDENTITY).read_bytes(),
                         preview.identity_header(self.manifest_sha, "1.333.0", self.args.provider_build))

    def test_changed_pin_and_fourth_record_refused(self):
        self.rewrite_manifest(lambda data: data["records"][0].update(sha256="0" * 64))
        with self.assertRaisesRegex(ValueError, "exactly the three reviewed records"):
            self.pins()
        self.inputs.joinpath("manifest.json").write_bytes((self.source / "manifest.json").read_bytes())
        self.rewrite_manifest(lambda data: data["records"].append(
            {"filename": "Mac17,7-26C62-full.json", "sha256": "0" * 64}))
        with self.assertRaisesRegex(ValueError, "exactly the three reviewed records"):
            self.pins()

    def test_changed_bytes_and_symlink_refused(self):
        pins = self.pins()
        name = next(iter(pins))
        record = self.inputs / name
        record.write_bytes(record.read_bytes() + b" ")
        with self.assertRaisesRegex(ValueError, "pin mismatch"):
            preview.stage(self.args, pins)
        record.unlink()
        record.symlink_to(self.source / name)
        with self.assertRaises((ValueError, OSError)):
            preview.stage(self.args, pins)

    def test_extra_output_refused(self):
        pins = self.pins()
        preview.stage(self.args, pins)
        (self.output / preview.RESOURCE / "extra.json").write_text("{}")
        with preview.open_directory(self.output / preview.RESOURCE) as directory:
            with self.assertRaisesRegex(ValueError, "unexpected or missing"):
                preview.inspect(directory, pins)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--work-root", type=Path, required=True)
    args = parser.parse_args()
    PreviewStageTest.source = args.source.resolve()
    PreviewStageTest.work_root = args.work_root.resolve()
    unittest.main(argv=[__file__])


if __name__ == "__main__":
    main()
