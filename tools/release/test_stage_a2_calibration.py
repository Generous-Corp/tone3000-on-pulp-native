"""Exercise the release boundary with opaque temporary bytes and cmake -P."""
from copy import deepcopy
import hashlib
import json
import os
import plistlib
from pathlib import Path
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

import validate_v004 as installer
from stage_a2_calibration import HEADER_NAME, MAX_RECORD_BYTES, RESOURCE_NAME, check_release_sdk, parse_pin
from stage_a2_timing import check_bundle
from validate_v004 import APPROVED_SDK, APPROVED_SDK_V005

ADMISSION_EXECUTABLE_NAME = "TONE3000 Native Preview"
SCRIPT = Path(__file__).with_name("stage_a2_calibration.py").resolve()
CMAKE_MODULE = SCRIPT.parents[2] / "native/cmake/A2CalibrationResources.cmake"
SDK = APPROVED_SDK_V005.sdk  # the reviewed M5 pair ships in v0.0.5
PROVIDER = "fixture-provider.456"
# v0.0.5 stages only the reviewed M5 pair; filename grammar tests keep a synthetic name.
LITE = "Mac17,7-26C62-lite.json"
FULL = "Mac17,7-26C62-full.json"
SYNTHETIC_LITE = "Mac123,4-25A100a-lite.json"
# Seeds a previous generation that holds more than the reviewed pair, so retirement
# can be exercised. Only the release-pair guard is bypassed; everything else runs.
UNGUARDED = ("import sys, stage_a2_calibration as m; m.require_release_pair = lambda *a, **k: None; "
             "m.require_reviewed_pair = lambda *a, **k: None; "
             "sys.argv = ['stage_a2_calibration.py', *sys.argv[1:]]; m.main()")
PAYLOADS = {LITE: b"opaque\x00lite\r\n", FULL: b"opaque\xfffull\n"}


def sha256(data):
    return hashlib.sha256(data).hexdigest()


class StagingTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix="a2 fixtures ")
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.inputs = self.root / "approved inputs"
        self.inputs.mkdir()
        self.output = self.root / "generated"
        self.records_dir = self.output / RESOURCE_NAME
        self.manifest = self.inputs / "operator-manifest.json"
        self.header = self.output / HEADER_NAME
        self.bundle = self.root / "Test.app/Contents"
        self.approvals = {
            "sdk_version": SDK,
            "provider_build": PROVIDER,
            "records": [{"filename": name, "sha256": sha256(data)} for name, data in PAYLOADS.items()],
        }
        for name, data in PAYLOADS.items():
            original = self.inputs / name
            original.write_bytes(data)
            original.chmod(0o600)
        self.manifest_hash = self.write_manifest(self.approvals)

    def write_manifest(self, approvals):
        data = (json.dumps(approvals) + "\n").encode()
        self.manifest.write_bytes(data)
        return sha256(data)

    def stage_args(self, **overrides):
        options = {
            "manifest": self.manifest,
            "manifest-sha256": self.manifest_hash,
            "sdk-version": SDK,
            "release-version": "0.0.5",
            "provider-build": PROVIDER,
            "output": self.output,
        }
        options.update(overrides)
        return ["stage", *(f"--{key}={value}" for key, value in options.items() if value is not None)]

    def command(self, args, failure=None, unguarded=False):
        argv = [sys.executable, "-B", "-c", UNGUARDED, *args] if unguarded else [sys.executable, "-B", SCRIPT, *args]
        result = subprocess.run(
            argv, text=True, capture_output=True, timeout=10, umask=0o077,
            env={**os.environ, "PYTHONPATH": str(SCRIPT.parent)},
        )
        if failure is None:
            self.assertEqual(result.returncode, 0, result.stderr)
        else:
            self.assertNotEqual(result.returncode, 0, result.stdout)
            self.assertIn(failure, result.stderr)
        return result.stdout

    def test_stages_only_pinned_bytes_and_a_deterministic_lookup(self):
        for tier in ("lite", "full"):
            os.mkfifo(self.inputs / f"Mac999,1-25B1-{tier}.json")
        expected_pins = [f"{name}:{sha256(PAYLOADS[name])}" for name in sorted(PAYLOADS)]
        self.assertEqual(self.command(self.stage_args()).splitlines(), expected_pins)
        self.assertCountEqual(os.listdir(self.records_dir), PAYLOADS)
        self.assertEqual(stat.S_IMODE(self.records_dir.stat().st_mode), 0o755)
        previous = {}
        for name, data in PAYLOADS.items():
            path = self.records_dir / name
            self.assertEqual(path.read_bytes(), data)
            self.assertEqual(stat.S_IMODE(path.stat().st_mode), 0o644)
            self.assertFalse(path.samefile(self.inputs / name))
            previous[path] = path.stat().st_mtime_ns
        lookup = self.header.read_text()
        self.assertIn("inline constexpr std::array<A2CalibrationApproval, 2> a2CalibrationApprovals", lookup)
        self.assertEqual(lookup.count('.json", "'), 2)
        for name, data in PAYLOADS.items():
            self.assertIn(f'{{"{name}", "{sha256(data)}"}}', lookup)
        previous[self.header] = self.header.stat().st_mtime_ns
        self.assertEqual(self.command(self.stage_args()).splitlines(), expected_pins)
        self.assertEqual({path: path.stat().st_mtime_ns for path in previous}, previous)

    def test_release_policy_rejects_other_valid_pair_and_v004_with_matching_sdk(self):
        self.command(self.stage_args())  # reviewed M5 control
        approvals = deepcopy(self.approvals)
        for row in approvals["records"]:
            old = row["filename"]
            row["filename"] = old.replace("Mac17,7-26C62", "Mac9,6-25A100a")
            (self.inputs / row["filename"]).write_bytes(PAYLOADS[old])
        pin = self.write_manifest(approvals)
        self.command(self.stage_args(**{"manifest-sha256": pin}), "inventory must be exactly")
        approvals["sdk_version"] = APPROVED_SDK.sdk
        pin = self.write_manifest(approvals)
        self.command(self.stage_args(**{"manifest-sha256": pin, "sdk-version": APPROVED_SDK.sdk,
                                        "release-version": "0.0.4"}), "has no reviewed A2 calibration pair")

    def test_independent_manifest_digest_is_required_and_checked_before_parsing(self):
        self.command(self.stage_args(**{"manifest-sha256": None}), "required")
        self.command(self.stage_args(**{"manifest-sha256": "bad"}), "independently supplied")
        self.manifest.write_bytes(b"not valid JSON")
        self.command(self.stage_args(), "manifest SHA-256 mismatch")
        self.assertFalse(self.output.exists())

    def test_exact_sdk_and_provider_are_required(self):
        for field, expected in (("sdk-version", "require Pulp_VERSION"),
                                ("release-version", "unsupported installer release version"),
                                ("provider-build", "expected provider_build")):
            with self.subTest(field=field):
                self.command(self.stage_args(**{field: None}), "required")
                self.command(self.stage_args(**{field: "wrong.456"}), expected)
        digest = self.write_manifest(dict(self.approvals, sdk_version="1.2.3"))
        self.command(self.stage_args(**{"manifest-sha256": digest}), "expected sdk_version")
        self.assertFalse(self.header.exists())

    def test_manifest_rejects_duplicate_keys_and_record_alias_fields(self):
        data = self.manifest.read_bytes().replace(b'"sdk_version":', b'"sdk_version": "1.2.3", "sdk_version":')
        self.manifest.write_bytes(data)
        self.command(self.stage_args(**{"manifest-sha256": sha256(data)}), "duplicate manifest key")
        for key in ("path", "validated", "kind"):
            approvals = deepcopy(self.approvals)
            approvals["records"][0][key] = LITE
            digest = self.write_manifest(approvals)
            self.command(self.stage_args(**{"manifest-sha256": digest}), "only filename and sha256")

    def test_duplicate_and_case_colliding_filenames_are_rejected(self):
        for name in (LITE, LITE.replace("Mac", "mac")):
            approvals = deepcopy(self.approvals)
            approvals["records"].append({"filename": name, "sha256": sha256(PAYLOADS[LITE])})
            digest = self.write_manifest(approvals)
            self.command(self.stage_args(**{"manifest-sha256": digest}), "duplicate or case-colliding")

    def test_canonical_filename_and_digest_rules(self):
        pin = sha256(b"fixture")
        self.assertEqual(parse_pin(SYNTHETIC_LITE, pin), ("Mac123,4", "25A100a", "lite"))
        self.assertEqual(parse_pin("A" * 60 + "0,1-1A0-full.json", pin)[0], "A" * 60 + "0,1")
        self.assertEqual(parse_pin("Mac0,1-" + "1" * 61 + "A0-full.json", pin)[1], "1" * 61 + "A0")
        for name in (
            "./" + SYNTHETIC_LITE, "../" + SYNTHETIC_LITE, "/" + SYNTHETIC_LITE, "dir/" + SYNTHETIC_LITE, "dir\\" + SYNTHETIC_LITE,
            SYNTHETIC_LITE.replace("-lite", "-Lite"), SYNTHETIC_LITE.replace(".json", ".JSON"),
            SYNTHETIC_LITE.replace("Mac", "Mác"), SYNTHETIC_LITE.replace("123,4", "123.4"),
            SYNTHETIC_LITE.replace("25A100a", "25a100a"), SYNTHETIC_LITE.replace("25A100a", "25A100aa"),
            SYNTHETIC_LITE.replace("25A100a", "25A100A"), "A" * 61 + "0,1-1A0-full.json",
            "Mac1,0-" + "1" * 62 + "A0-full.json", SYNTHETIC_LITE + "\n",
        ):
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, "canonical record filename"):
                parse_pin(name, pin)
        for invalid in ("", pin.upper(), pin[:-1], "g" + pin[1:], None):
            with self.subTest(pin=invalid), self.assertRaisesRegex(ValueError, "lowercase SHA-256"):
                parse_pin(SYNTHETIC_LITE, invalid)

    def test_requires_both_tiers_for_each_model_and_os_build(self):
        for filename in (None, FULL.replace("17,7", "99,9"), FULL.replace("26C62", "26C63")):
            approvals = deepcopy(self.approvals)
            if filename is None:
                approvals["records"].pop()
            else:
                approvals["records"][1]["filename"] = filename
            digest = self.write_manifest(approvals)
            self.command(self.stage_args(**{"manifest-sha256": digest}), "expected both Lite and Full")

    def test_file_size_bounds_including_exact_max(self):
        source = self.inputs / LITE
        for size in (0, MAX_RECORD_BYTES + 1):
            with source.open("wb") as file:
                file.truncate(size)
            self.command(self.stage_args(), f"1 through {MAX_RECORD_BYTES} bytes")
        with source.open("wb") as file:
            file.truncate(MAX_RECORD_BYTES)
        digest = hashlib.sha256()
        for _ in range(MAX_RECORD_BYTES // (1024 * 1024)):
            digest.update(bytes(1024 * 1024))
        self.approvals["records"][0]["sha256"] = digest.hexdigest()
        pin = self.write_manifest(self.approvals)
        self.command(self.stage_args(**{"manifest-sha256": pin}))
        self.assertEqual((self.records_dir / LITE).stat().st_size, MAX_RECORD_BYTES)

    def test_unapproved_bytes_do_not_replace_previous_stage(self):
        self.command(self.stage_args())
        previous_header = self.header.read_bytes()
        (self.inputs / FULL).write_bytes(b"new approved full")
        self.approvals["records"][1]["sha256"] = sha256(b"new approved full")
        (self.inputs / LITE).write_bytes(b"unapproved lite")
        digest = self.write_manifest(self.approvals)
        self.command(self.stage_args(**{"manifest-sha256": digest}), "record SHA-256 mismatch")
        self.assertEqual(self.header.read_bytes(), previous_header)
        for name, data in PAYLOADS.items():
            self.assertEqual((self.records_dir / name).read_bytes(), data)

        (self.inputs / LITE).write_bytes(PAYLOADS[LITE])
        self.command(self.stage_args(**{"manifest-sha256": digest}))
        self.assertEqual((self.records_dir / FULL).read_bytes(), b"new approved full")
        self.assertIn(sha256(b"new approved full"), self.header.read_text())

    def test_same_pin_tampering_is_rejected_without_repair(self):
        self.command(self.stage_args())
        tampered = self.records_dir / LITE
        tampered.write_bytes(b"tampered generated record")
        self.command(self.stage_args(), "record SHA-256 mismatch")
        self.assertEqual(tampered.read_bytes(), b"tampered generated record")

    def test_missing_wrong_case_and_nonregular_records_are_rejected(self):
        original = self.inputs / LITE
        original.unlink()
        self.command(self.stage_args(), "No such file")
        variant = self.inputs / LITE.replace("Mac", "mac")
        variant.write_bytes(PAYLOADS[LITE])
        result = subprocess.run(
            [sys.executable, "-B", SCRIPT, *self.stage_args()], text=True, capture_output=True, timeout=10,
        )
        self.assertNotEqual(result.returncode, 0)
        self.assertRegex(result.stderr, "No such file|filename case mismatch")
        variant.unlink()
        os.mkfifo(original)
        self.command(self.stage_args(), "expected a regular file")

    def test_external_symlinks_are_rejected_at_every_input_level(self):
        manifest_alias = self.inputs / "manifest-alias.json"
        manifest_alias.symlink_to(self.manifest)
        self.command(self.stage_args(manifest=manifest_alias), "A2 calibration:")
        directory_alias = self.root / "input alias"
        directory_alias.symlink_to(self.inputs, target_is_directory=True)
        self.command(self.stage_args(manifest=directory_alias / self.manifest.name), "A2 calibration:")
        record = self.inputs / LITE
        other = self.root / "same approved bytes"
        record.rename(other)
        record.symlink_to(other)
        self.command(self.stage_args(), "A2 calibration:")
        self.assertFalse(self.header.exists())

    def test_stale_staged_extras_and_linked_output_are_rejected(self):
        self.command(self.stage_args())
        extra = self.records_dir / "stale.json"
        extra.write_bytes(b"stale")
        self.command(self.stage_args(), "unexpected entries")
        extra.unlink()
        resource = self.records_dir / FULL
        resource.unlink()
        resource.symlink_to(self.inputs / FULL)
        self.command(self.stage_args(), "A2 calibration:")
        self.assertTrue(resource.is_symlink())
        self.assertEqual((self.inputs / FULL).read_bytes(), PAYLOADS[FULL])

    def test_bundle_audit_checks_inventory_and_pins(self):
        pins = self.command(self.stage_args()).splitlines()
        audit = ["audit", f"--output={self.output}", f"--bundle-contents={self.bundle}"]
        destination = self.bundle / "Resources" / RESOURCE_NAME
        self.command([*audit, *pins], "No such file")
        shutil.copytree(self.records_dir, destination)
        self.command([*audit, *pins])

        header = self.header.read_bytes()
        self.header.write_bytes(header.replace(sha256(PAYLOADS[LITE]).encode(), b"a" * 64))
        self.command([*audit, *pins], "lookup does not match approved records")
        self.header.write_bytes(header)
        (destination / "stale.json").write_bytes(b"stale")
        self.command([*audit, *pins], "unexpected entries")
        (destination / "stale.json").unlink()
        (destination / LITE).write_bytes(b"tampered bundle")
        self.command([*audit, *pins], "record SHA-256 mismatch")
        (destination / LITE).write_bytes(PAYLOADS[LITE])
        (self.records_dir / FULL).write_bytes(b"tampered stage")
        self.command([*audit, *pins], "record SHA-256 mismatch")
        (self.records_dir / FULL).unlink()
        self.command([*audit, *pins], "missing approved records")

    def test_direct_commands_refuse_a_previously_staged_pair_no_release_reviewed(self):
        # An earlier generation staged for another machine stays on disk. Neither the
        # populate nor the audit command may accept it, though its hashes are intact.
        other = {name.replace("17,7-26C62", "15,14-26C91"): data for name, data in PAYLOADS.items()}
        for name, data in other.items():
            (self.inputs / name).write_bytes(data)
        pin = self.write_manifest(dict(self.approvals, records=[
            {"filename": name, "sha256": sha256(data)} for name, data in other.items()]))
        stage = self.stage_args(**{"manifest-sha256": pin})
        self.command(stage, "must be exactly")
        pins = self.command(stage, unguarded=True).splitlines()
        self.assertEqual(len(pins), 2)
        shutil.copytree(self.records_dir, self.bundle / "Resources" / RESOURCE_NAME)
        for mode in ("audit", "populate"):
            command = [mode, f"--output={self.output}", f"--bundle-contents={self.bundle}", *pins]
            with self.subTest(mode=mode):
                self.command(command, "not a reviewed release pair")
                # Only the release policy stops it: the same staged bytes pass with it lifted.
                self.command(command, unguarded=True)

    def test_audit_rejects_malformed_pin_sets_before_lookup(self):
        pins = self.command(self.stage_args()).splitlines()
        audit = ["audit", f"--output={self.output}", f"--bundle-contents={self.bundle}"]
        shutil.copytree(self.records_dir, self.bundle / "Resources" / RESOURCE_NAME)
        for bad, error in (
            ([*pins, pins[0]], "duplicate or case-colliding"),
            ([*pins, pins[0].replace("Mac", "MAC")], "duplicate or case-colliding"),
            (pins[:1], "expected both Lite and Full"),
            ([pins[0].split(":")[0] + ":" + "0" * 64, *pins], "duplicate or case-colliding"),
        ):
            with self.subTest(bad=bad):
                self.command([*audit, *bad], error)

    def test_withdraw_pair_in_stage_and_bundle(self):
        extra = {name.replace("17,7", "222,1"): data + b"second" for name, data in PAYLOADS.items()}
        large = deepcopy(self.approvals)
        for name, data in extra.items():
            (self.inputs / name).write_bytes(data)
            large["records"].append({"filename": name, "sha256": sha256(data)})
        pins = self.command(self.stage_args(**{"manifest-sha256": self.write_manifest(large)}),
                            unguarded=True).splitlines()
        bundle = [f"--output={self.output}", f"--bundle-contents={self.bundle}"]
        self.command(["populate", *bundle, *pins], unguarded=True)
        self.write_manifest(self.approvals)
        pins = self.command(self.stage_args()).splitlines()
        self.command(["populate", *bundle, *pins])
        self.command(["audit", *bundle, *pins])
        for directory in (self.records_dir, self.bundle / "Resources" / RESOURCE_NAME):
            self.assertEqual(set(os.listdir(directory)), set(PAYLOADS))
        for name in extra:
            self.assertTrue((self.inputs / name).is_file())

    def test_reject_cross_generation_case_change_before_mutation(self):
        self.command(self.stage_args())
        previous = self.header.read_bytes()
        changed = deepcopy(self.approvals)
        for record in changed["records"]:
            old = record["filename"]
            new = old.replace("Mac", "MAC")
            (self.inputs / old).rename(self.inputs / new)
            record["filename"] = new
        pin = self.write_manifest(changed)
        self.command(self.stage_args(**{"manifest-sha256": pin}), "case-only", unguarded=True)
        self.assertEqual(self.header.read_bytes(), previous)
        self.assertEqual(set(os.listdir(self.records_dir)), set(PAYLOADS))
        for name in PAYLOADS:
            self.assertEqual((self.records_dir / name).read_bytes(), PAYLOADS[name])

    def test_retire_pair_from_valid_previous_stage(self):
        large = deepcopy(self.approvals)
        for name, data in PAYLOADS.items():
            name = name.replace("17,7", "555,5")
            (self.inputs / name).write_bytes(data)
            large["records"].append({"filename": name, "sha256": sha256(data)})
        self.command(self.stage_args(**{"manifest-sha256": self.write_manifest(large)}), unguarded=True)
        self.write_manifest(self.approvals)
        self.command(self.stage_args())
        self.assertEqual(set(os.listdir(self.records_dir)), set(PAYLOADS))

    def test_retired_bundle_inventory_survives_missing_index(self):
        target = self.root / "retired/Removed.aaxplugin/Contents/Resources" / RESOURCE_NAME
        target.mkdir(parents=True)
        (target / LITE).write_bytes(PAYLOADS[LITE])
        args = ["cmake", f"-DT3K_A2_BUNDLE_ROOT={self.root}",
                f"-DT3K_A2_BUNDLE_INDEX={self.root}/missing", "-P", CMAKE_MODULE]
        result = subprocess.run(args, capture_output=True, text=True, timeout=10)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Removed.aaxplugin", result.stderr)
        self.assertEqual((target / LITE).read_bytes(), PAYLOADS[LITE])

    def test_population_refuses_linked_destination_before_any_copy(self):
        pins = self.command(self.stage_args()).splitlines()
        otherwise_empty = self.root / "untouched"
        otherwise_empty.mkdir()
        self.bundle.mkdir(parents=True)
        resources = self.bundle / "Resources"
        for location in (resources, resources / RESOURCE_NAME):
            with self.subTest(location=location):
                location.parent.mkdir(exist_ok=True)
                location.symlink_to(otherwise_empty, target_is_directory=True)
                self.command(["populate", f"--output={self.output}",
                              f"--bundle-contents={self.bundle}", *pins], "A2 calibration:")
                self.assertEqual(list(otherwise_empty.iterdir()), [])
                location.unlink()

    def cmake(self, content, *params):
        script = self.root / "fixture.cmake"
        script.write_text(f'cmake_minimum_required(VERSION 3.24)\n{content}\n')
        return subprocess.run(
            ["cmake", *params, "-P", script], cwd=self.root,
            text=True, capture_output=True, timeout=20, umask=0o077,
        )

    def test_cmake_stages_explicit_inputs_and_reports_exact_paths(self):
        export = self.root / "resources.txt"
        result = self.cmake(
            'set(T3K_BUILD_VERSION "0.0.5")\n'
            f'set(Pulp_VERSION "{SDK}")\n'
            f'include("{CMAKE_MODULE}")\n'
            f'file(WRITE "{export}" "${{_a2_resources}}")',
            f"-DPython3_EXECUTABLE={sys.executable}",
            f"-DT3K_A2_CALIBRATION_MANIFEST={self.manifest}",
            f"-DT3K_A2_CALIBRATION_MANIFEST_SHA256={self.manifest_hash}",
            f"-DT3K_A2_CALIBRATION_PROVIDER_BUILD={PROVIDER}",
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        stage = self.root / "Tone3000A2Calibration"
        expected = [stage / RESOURCE_NAME / name for name in sorted(PAYLOADS)]
        self.assertEqual(export.read_text().split(";"), [str(path) for path in expected])
        for path in expected:
            self.assertEqual(path.read_bytes(), PAYLOADS[path.name])
        self.assertTrue((stage / HEADER_NAME).is_file())

    def test_cmake_default_has_no_python_or_output_and_partial_opt_in_fails(self):
        result = self.cmake(
            'function(find_package)\n'
            '  message(FATAL_ERROR "default path must not look up Python")\n'
            'endfunction()\n'
            f'include("{CMAKE_MODULE}")\n'
            't3k_add_a2_calibration_resources(Tone3000Native)\n'
            'if(_a2_enabled OR _a2_resources)\n'
            '  message(FATAL_ERROR "default path must not have staged resources")\n'
            'endif()'
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertFalse((self.root / "Tone3000A2Calibration").exists())
        result = self.cmake(
            f'set(Pulp_VERSION "{SDK}")\ninclude("{CMAKE_MODULE}")',
            f"-DT3K_A2_CALIBRATION_MANIFEST={self.manifest}",
        )
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("requires a manifest, its independent SHA-256", result.stderr)
        self.assertFalse((self.root / "Tone3000A2Calibration").exists())

    def test_cmake_release_approvals_require_approved_sdk(self):
        options = (
            f"-DT3K_A2_CALIBRATION_MANIFEST={self.manifest}",
            f"-DT3K_A2_CALIBRATION_MANIFEST_SHA256={self.manifest_hash}",
            f"-DT3K_A2_CALIBRATION_PROVIDER_BUILD={PROVIDER}",
        )
        held = self.cmake(
            'set(T3K_BUILD_VERSION "0.0.5")\n'
            'set(Pulp_VERSION "1.320.0")\n'
            f'include("{CMAKE_MODULE}")', *options,
        )
        self.assertNotEqual(held.returncode, 0)
        self.assertIn(f"require Pulp_VERSION {SDK}", held.stderr)

        generic = self.cmake(
            'set(Pulp_VERSION "1.2.3")\n'
            f'include("{CMAKE_MODULE}")',
        )
        self.assertEqual(generic.returncode, 0, generic.stderr)

    def test_cmake_rejects_calibration_for_other_product_versions(self):
        for product in ("0.0.4", "0.0.50", "0.0.5-r1", ""):
            with self.subTest(product=product):
                approvals = dict(self.approvals, sdk_version=APPROVED_SDK.sdk if product == "0.0.4" else SDK)
                manifest_hash = self.write_manifest(approvals)
                result = self.cmake(
                    f'set(T3K_BUILD_VERSION "{product}")\n'
                    f'set(Pulp_VERSION "{APPROVED_SDK.sdk if product == "0.0.4" else SDK}")\ninclude("{CMAKE_MODULE}")',
                    f"-DPython3_EXECUTABLE={sys.executable}",
                    f"-DT3K_A2_CALIBRATION_MANIFEST={self.manifest}",
                    f"-DT3K_A2_CALIBRATION_MANIFEST_SHA256={manifest_hash}",
                    f"-DT3K_A2_CALIBRATION_PROVIDER_BUILD={PROVIDER}",
                )
                self.assertNotEqual(result.returncode, 0, result.stdout)
                self.assertIn("has no reviewed A2 calibration pair" if product == "0.0.4" else "A2 calibration:", result.stderr)
                self.assertFalse((self.root / "Tone3000A2Calibration").exists())

    def test_calibration_uses_exact_successor_pin(self):
        successor = APPROVED_SDK._replace(sdk="9.8.7")
        with patch.object(installer, "APPROVED_SDK_V005", successor):
            check_release_sdk("0.0.5", successor.sdk)
            check_release_sdk("0.0.4", APPROVED_SDK.sdk)
            for product, sdk in (("0.0.5", SDK), ("0.0.4", successor.sdk),
                                 ("0.0.5", "9.8.70"), ("0.0.5", "9.8.7-rc1")):
                with self.subTest(product=product, sdk=sdk), self.assertRaisesRegex(
                        ValueError, "require Pulp_VERSION"):
                    check_release_sdk(product, sdk)
        held = successor._replace(sdk="1.320.0")
        renamed = successor._replace(sdk_archive_sha256=next(iter(installer.HELD_SDK_ARCHIVE_SHA256)))
        for pin in (None, held, renamed, *installer.DIAGNOSTIC_SDKS):
            with self.subTest(pin=pin), patch.object(installer, "APPROVED_SDK_V005", pin):
                with self.assertRaisesRegex(ValueError, "approved SDK"):
                    check_release_sdk("0.0.5", pin.sdk if pin else SDK)

    def test_cmake_opt_out_rejects_a_stale_bundle_without_python(self):
        args = ["cmake", f"-DT3K_A2_OPT_OUT_BUNDLE_CONTENTS={self.bundle}", "-P", CMAKE_MODULE]
        result = subprocess.run(args, capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stderr)
        resource_dir = self.bundle / "Resources" / RESOURCE_NAME
        resource_dir.mkdir(parents=True)
        (resource_dir / LITE).write_bytes(PAYLOADS[LITE])
        result = subprocess.run(args, capture_output=True, text=True, timeout=10)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Stale A2 calibration directory after opt-out", result.stderr)

    @unittest.skipUnless(sys.platform == "darwin", "requires a Darwin CMake generator")
    def test_darwin_admission_renderer_is_private_and_retired_after_fresh_opt_out(self):
        """Link the private bundle and prove the old renderer stays unbundled."""
        command = os.environ.get("T3K_GOVERNED_BUILD") or shutil.which("governed-build.sh")
        if not command:
            self.skipTest("Set T3K_GOVERNED_BUILD to Pulp tools/ci/governed-build.sh")
        governed = Path(command).resolve(strict=True)
        from test_stage_a2_timing import fixtures as timing_fixtures

        fixture = Path(tempfile.mkdtemp(prefix=".a2-admission-fixture-", dir=SCRIPT.parent))
        self.addCleanup(lambda: shutil.rmtree(fixture, ignore_errors=True))
        inputs = fixture / "approved inputs"
        options = timing_fixtures(inputs, sdk=SDK, provider=PROVIDER, revision=APPROVED_SDK_V005.pulp)
        project = fixture / "CMakeLists.txt"
        project.write_text(
            "cmake_minimum_required(VERSION 3.24)\n"
            "project(A2AdmissionFixture LANGUAGES CXX)\n"
            'set(T3K_BUILD_VERSION "0.0.5")\n'
            f'set(Pulp_VERSION "{SDK}")\n'
            f'include("{CMAKE_MODULE}")\n'
            "option(T3K_A2_ADMISSION_RENDERER \"private renderer\" OFF)\n"
            "add_library(Tone3000Native_Core STATIC core.cpp)\n"
            "target_compile_features(Tone3000Native_Core PUBLIC cxx_std_23)\n"
            "add_executable(Tone3000Native_Standalone MACOSX_BUNDLE renderer.cpp)\n"
            "target_link_libraries(Tone3000Native_Standalone PRIVATE Tone3000Native_Core)\n"
            "add_executable(tone3000-render-model EXCLUDE_FROM_ALL renderer.cpp)\n"
            "target_link_libraries(tone3000-render-model PRIVATE Tone3000Native_Core)\n"
            "add_library(Tone3000Native::Processor ALIAS Tone3000Native_Core)\n"
            "add_library(Pulp::host INTERFACE IMPORTED)\n"
            "set(T3K_A2_PROVIDER_API_AVAILABLE ON CACHE BOOL \"fixture provider\")\n"
            "if(NOT T3K_FORMAT_TEST_ONLY)\n"
            "  t3k_add_a2_admission_renderer(Tone3000Native renderer.cpp 0.0.5)\n"
            "endif()\n"
            "t3k_add_a2_calibration_resources(Tone3000Native)\n"
        )
        (fixture / "core.cpp").write_text(
            "#if defined(T3K_HAS_A2_MEASURED_TIMING_APPROVALS)\n"
            "#include T3K_A2_MEASURED_TIMING_HEADER\n"
            "#endif\n"
            "int fixture_core() { return 0; }\n"
        )
        (fixture / "renderer.cpp").write_text("int fixture_core(); int main() { return fixture_core(); }\n")
        build = fixture / "build"

        def configure(failure=None, generator="Ninja", **extra):
            values = {"Python3_EXECUTABLE": sys.executable, **options,
                      "T3K_A2_ADMISSION_RENDERER": "ON", "T3K_PROCESSOR_ONLY": "OFF",
                      "CMAKE_DISABLE_FIND_PACKAGE_Python3": "OFF",
                      "T3K_FORMAT_TEST_ONLY": "OFF"}
            values.update(extra)
            result = subprocess.run(
                ["cmake", "-S", fixture, "-B", build, "-G", generator, "-DCMAKE_BUILD_TYPE=Release",
                 *(f"-D{name}={value}" for name, value in values.items())],
                text=True, capture_output=True, timeout=30,
            )
            if failure is not None:
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(failure, result.stderr)
            else:
                self.assertEqual(result.returncode, 0, result.stderr)

        def build_targets(*targets, config="Release"):
            environment = os.environ.copy()
            environment.update({"PULP_BUILD_JOBS": "1", "PULP_BUILD_CLASS": "background",
                                "CMAKE_BUILD_PARALLEL_LEVEL": "1"})
            return subprocess.run(
                [governed, "cmake", "--build", build, "--config", config, "--target", *targets],
                text=True, capture_output=True, timeout=120, env=environment,
            )

        configure("requires all production calibration", T3K_A2_TIMING_MANIFEST="",
                  T3K_A2_TIMING_MANIFEST_SHA256="")
        # Missing, disabled and unrecognized declarations must fail closed.
        configure("requires a calibrated provider", T3K_A2_PROVIDER_API_AVAILABLE="ON")
        for declaration in ("OFF", "", "unknown"):
            configure("requires a calibrated provider", T3K_A2_PROVIDER_API_AVAILABLE="ON",
                      PULP_GPU_AUDIO_HAS_DAWN_SHARED_IO=declaration)
        configure("requires a calibrated provider", T3K_A2_PROVIDER_API_AVAILABLE="OFF",
                  _t3k_a2_api="ON", PULP_GPU_AUDIO_HAS_DAWN_SHARED_IO="ON")
        configure(T3K_A2_PROVIDER_API_AVAILABLE="ON",
                  _t3k_a2_api="OFF", PULP_GPU_AUDIO_HAS_DAWN_SHARED_IO="ON")
        private = build / f"A2AdmissionEvidence/{ADMISSION_EXECUTABLE_NAME}.app/Contents"
        result = build_targets("all")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertFalse((private / "MacOS" / ADMISSION_EXECUTABLE_NAME).exists())
        result = build_targets("Tone3000Native_A2Admission", "tone3000-render-model")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertTrue(private.is_dir())
        info = plistlib.loads((private / "Info.plist").read_bytes())
        self.assertEqual(info["CFBundleIdentifier"], "com.generouscorp.tone3000.a2admission")
        self.assertEqual(info["CFBundleVersion"], "0.0.5")
        self.assertTrue((private / "MacOS" / ADMISSION_EXECUTABLE_NAME).is_file())
        self.assertEqual(set(os.listdir(private / "Resources" / RESOURCE_NAME)), set(PAYLOADS))
        self.assertTrue((build / "tone3000-render-model").is_file())
        self.assertFalse((build / "tone3000-render-model.app").exists())

        # Restoring a different image need not trigger the linker. The
        # explicit evidence target must still validate the linked bytes.
        image = private / "MacOS" / ADMISSION_EXECUTABLE_NAME
        original = image.read_bytes()

        def corrupt_timing_marker(data):
            marker = b"T3K-A2-TIMING-LINK-v3"
            self.assertEqual(data.count(marker), 1)
            corrupted = data.replace(marker, b"X" * len(marker))
            self.assertNotEqual(corrupted, data)
            return corrupted

        with self.subTest(mode="incremental"):
            image.write_bytes(corrupt_timing_marker(original))
            result = build_targets("Tone3000Native_A2Admission")
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("mismatched timing", result.stdout + result.stderr)
        image.write_bytes(original)
        result = build_targets("Tone3000Native_A2Admission")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

        # An incrementally substituted plugin image must not satisfy the
        # admission audit, even when all calibration and timing pins remain
        # unchanged. Restore the real image after each isolated substitution.
        filetype = bytearray(original)
        struct.pack_into("<I", filetype, 12, 8)  # MH_BUNDLE instead of MH_EXECUTE
        image.write_bytes(filetype)
        result = build_targets("Tone3000Native_A2Admission")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("MH_EXECUTE", result.stdout + result.stderr)
        image.write_bytes(original)

        renamed = image.with_name("Tone3000Native")
        # A missing target would relink. Exercise the filename check
        # directly against the intact executable under the wrong name.
        image.rename(renamed)
        with self.assertRaisesRegex(ValueError, "unexpected executable filename"):
            check_bundle(private, None, admission=True)
        renamed.rename(image)
        result = build_targets("Tone3000Native_A2Admission")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

        # Reconfigure must catch a retired renderer even when the next
        # build has no shipping bundles, no Python or a fresh cache.
        off = {"T3K_A2_ADMISSION_RENDERER": "OFF"}
        for mode in ({}, {"T3K_PROCESSOR_ONLY": "ON"}, {"T3K_FORMAT_TEST_ONLY": "ON"}):
            with self.subTest(mode=mode):
                configure("Retired A2 evidence renderer", **off, **mode)
        shutil.rmtree(build / "Tone3000Native_Standalone.app")
        with self.subTest(mode="fresh"):
            fresh = subprocess.run(
                ["cmake", "--fresh", "-S", fixture, "-B", build, "-G", "Ninja",
                 "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_DISABLE_FIND_PACKAGE_Python3=TRUE"],
                text=True, capture_output=True, timeout=30,
            )
            self.assertNotEqual(fresh.returncode, 0)
            self.assertIn("Retired A2 evidence renderer", fresh.stderr)

        evidence = build / "A2AdmissionEvidence"
        retained = fixture / "retained"
        evidence.rename(retained)
        for component in (evidence, evidence / "Release"):
            component.parent.mkdir(exist_ok=True)
            component.symlink_to(retained, target_is_directory=True)
            with self.subTest(link=component):
                configure("Linked A2 evidence", **off)
            component.unlink()
        evidence.rmdir()
        # Exercise the CLI both before and after restoring a stale app to
        # an already configured tree. No bundle target runs in this build.
        for mode in ({}, {"T3K_PROCESSOR_ONLY": "ON"}, {"T3K_FORMAT_TEST_ONLY": "ON"}):
            configure(**off, **mode)
            clean = build_targets("tone3000-render-model")
            self.assertEqual(clean.returncode, 0, clean.stdout + clean.stderr)
            retained.rename(evidence)
            with self.subTest(cli=mode):
                stale = build_targets("tone3000-render-model")
                self.assertNotEqual(stale.returncode, 0)
                self.assertIn("Retired A2 evidence renderer", stale.stdout + stale.stderr)
            evidence.rename(retained)


        # Per-configuration overrides take precedence over the general output
        # directory unless the evidence target fixes its own location.
        build = fixture / "overridden"
        alternate = build / "alternate"
        name = f"{ADMISSION_EXECUTABLE_NAME}.app"
        target = "Tone3000Native_A2Admission"
        configure(PULP_GPU_AUDIO_HAS_DAWN_SHARED_IO="ON", CMAKE_RUNTIME_OUTPUT_DIRECTORY_RELEASE=alternate)
        result = build_targets(target)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        with self.subTest(mode="override"):
            self.assertFalse((alternate / name).exists())
            self.assertTrue((build / "A2AdmissionEvidence" / name).is_dir())
        with self.subTest(mode="override-off"):
            configure("Retired A2 evidence renderer", T3K_FORMAT_TEST_ONLY="ON", **off)

        # A second active configuration is valid, but stale timing or
        # calibration bytes in its app must not escape the common scan.
        build = fixture / "multi"
        configure(generator="Ninja Multi-Config", PULP_GPU_AUDIO_HAS_DAWN_SHARED_IO="ON",
                  CMAKE_CONFIGURATION_TYPES="Release;Debug", CMAKE_RUNTIME_OUTPUT_DIRECTORY_DEBUG=build / "elsewhere")
        for config in ("Release", "Debug", "Release"):
            result = build_targets(target, config=config)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertTrue((build / "A2AdmissionEvidence" / config / name).is_dir())
        debug = build / "A2AdmissionEvidence" / "Debug" / name / "Contents"
        stale_record = debug / "Resources" / RESOURCE_NAME / LITE
        stale_record.write_bytes(b"outdated")
        result = build_targets(target)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("stale calibration", result.stdout + result.stderr)
        stale_record.write_bytes(PAYLOADS[LITE])
        stale_image = debug / "MacOS" / ADMISSION_EXECUTABLE_NAME
        original_debug = stale_image.read_bytes()
        stale_image.write_bytes(corrupt_timing_marker(original_debug))
        result = build_targets(target)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("stale timing approval", result.stdout + result.stderr)
        stale_image.write_bytes(original_debug)
        single = dict(generator="Ninja Multi-Config", CMAKE_CONFIGURATION_TYPES="Release",
                      PULP_GPU_AUDIO_HAS_DAWN_SHARED_IO="ON")
        with self.subTest(mode="retired-debug-configure"):
            configure("Retired A2 evidence renderer", **single)
        parked = fixture / "inactive-debug"
        debug.parent.rename(parked)
        configure(**single)
        parked.rename(debug.parent)
        result = build_targets("tone3000-render-model")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Retired A2 evidence renderer", result.stdout + result.stderr)

    @unittest.skipUnless(sys.platform == "darwin", "requires a Darwin CMake generator")
    def test_real_darwin_bundles_audit_after_clean_and_incremental_population(self):
        command = os.environ.get("T3K_GOVERNED_BUILD") or shutil.which("governed-build.sh")
        if not command:
            self.skipTest("Set T3K_GOVERNED_BUILD to Pulp tools/ci/governed-build.sh")
        governed = Path(command).resolve(strict=True)
        self.assertTrue(governed.is_file() and os.access(governed, os.X_OK))
        fixture = Path(tempfile.mkdtemp(prefix=".a2-bundle-fixture-", dir=SCRIPT.parent))
        self.addCleanup(lambda: shutil.rmtree(fixture, ignore_errors=True))
        inputs = fixture / "approved inputs"
        inputs.mkdir()
        manifest = inputs / "operator-manifest.json"
        for name, data in PAYLOADS.items():
            (inputs / name).write_bytes(data)

        def write_manifest_for(payloads):
            approvals = {
                "sdk_version": SDK,
                "provider_build": PROVIDER,
                "records": [{"filename": name, "sha256": sha256(data)}
                            for name, data in payloads.items()],
            }
            data = (json.dumps(approvals) + "\n").encode()
            manifest.write_bytes(data)
            return sha256(data)

        (fixture / "main.c").write_text("int main(void) { return 0; }\n")
        (fixture / "plugin.c").write_text("void fixture_plugin(void) {}\n")
        project = fixture / "CMakeLists.txt"
        project.write_text(
            "cmake_minimum_required(VERSION 3.24)\n"
            "project(A2BundleFixture LANGUAGES C)\n"
            'set(T3K_BUILD_VERSION "0.0.5")\n'
            f'set(Pulp_VERSION "{SDK}")\n'
            f'include("{CMAKE_MODULE}")\n'
            "option(T3K_AAX_PREVIEW \"Build the optional AAX preview\" OFF)\n"
            "option(T3K_MACOS_AUV3 \"Build the optional AUv3 preview\" OFF)\n"
            "add_library(Tone3000Native_Core STATIC plugin.c)\n"
            "add_executable(Tone3000Native_Standalone MACOSX_BUNDLE main.c)\n"
            "add_executable(tone3000-render-model EXCLUDE_FROM_ALL main.c)\n"
            "target_link_libraries(tone3000-render-model PRIVATE Tone3000Native_Core)\n"
            "add_library(Tone3000Native_AU MODULE plugin.c)\n"
            "add_library(Tone3000Native_VST3 MODULE plugin.c)\n"
            "add_library(Tone3000Native_CLAP MODULE plugin.c)\n"
            "set_target_properties(Tone3000Native_AU PROPERTIES BUNDLE TRUE BUNDLE_EXTENSION component)\n"
            "set_target_properties(Tone3000Native_VST3 PROPERTIES BUNDLE TRUE BUNDLE_EXTENSION vst3)\n"
            "set_target_properties(Tone3000Native_CLAP PROPERTIES BUNDLE TRUE BUNDLE_EXTENSION clap)\n"
            "if(T3K_AAX_PREVIEW)\n"
            '  set(AAX_DIR "AAX" CACHE STRING "Test output subdirectory")\n'
            "  add_library(Tone3000Native_AAX MODULE plugin.c)\n"
            '  set_target_properties(Tone3000Native_AAX PROPERTIES BUNDLE TRUE BUNDLE_EXTENSION aaxplugin '
            'OUTPUT_NAME "TONE3000 Native Preview" LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/${AAX_DIR}")\n'
            "endif()\n"
            "if(T3K_MACOS_AUV3)\n"
            "  add_executable(Tone3000Native_AUv3Host MACOSX_BUNDLE main.c)\n"
            "  add_library(Tone3000Native_AUv3 MODULE plugin.c)\n"
            "  set_target_properties(Tone3000Native_AUv3 PROPERTIES BUNDLE TRUE BUNDLE_EXTENSION appex)\n"
            "endif()\n"
            "t3k_add_a2_calibration_resources(Tone3000Native)\n"
        )
        build = fixture / "build"

        def configure(manifest_hash, **extra):
            options = {
                "Python3_EXECUTABLE": sys.executable,
                "T3K_A2_CALIBRATION_MANIFEST": manifest,
                "T3K_A2_CALIBRATION_MANIFEST_SHA256": manifest_hash,
                "T3K_A2_CALIBRATION_PROVIDER_BUILD": PROVIDER,
            }
            options.update(extra)
            result = subprocess.run(
                ["cmake", "-S", fixture, "-B", build, "-G", "Ninja",
                 "-DCMAKE_BUILD_TYPE=Release", *(f"-D{key}={value}" for key, value in options.items())],
                text=True, capture_output=True, timeout=30,
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            return result

        def build_all(expected=0, *, targets=()):
            environment = os.environ.copy()
            environment.update({
                "PULP_BUILD_JOBS": "1",
                "PULP_BUILD_CLASS": "background",
                "CMAKE_BUILD_PARALLEL_LEVEL": "1",
            })
            result = subprocess.run(
                [governed, "cmake", "--build", build, *(["--target", *targets] if targets else [])],
                text=True, capture_output=True, timeout=120, env=environment,
            )
            self.assertEqual(result.returncode, expected,
                             result.stdout + result.stderr)
            return result

        manifest_hash = write_manifest_for(PAYLOADS)
        configure(manifest_hash, T3K_AAX_PREVIEW="ON", T3K_MACOS_AUV3="ON")
        release = tuple("Tone3000Native_" + name for name in ("AU", "VST3", "CLAP", "AAX", "Standalone"))
        build_all(targets=release)
        build_all(targets=("Tone3000Native_AUv3", "Tone3000Native_AUv3Host"))
        extensions = {
            "Standalone": "app", "AU": "component", "VST3": "vst3",
            "CLAP": "clap", "AAX": "aaxplugin", "AUv3": "appex", "AUv3Host": "app",
        }

        def bundle_resource(format_name):
            bundle = build / f"Tone3000Native_{format_name}.{extensions[format_name]}"
            if format_name == "AAX":
                bundle = build / "AAX/TONE3000 Native Preview.aaxplugin"
            self.assertTrue(bundle.is_dir(), bundle)
            resource_dir = bundle / "Contents" / "Resources" / RESOURCE_NAME
            self.assertEqual(set(os.listdir(resource_dir)), set(PAYLOADS))
            return resource_dir

        for format_name in extensions:
            resource_dir = bundle_resource(format_name)
            for name, data in PAYLOADS.items():
                self.assertEqual((resource_dir / name).read_bytes(), data)

        build_all()
        tampered = bundle_resource("Standalone") / LITE
        tampered.write_bytes(b"tampered bundle record")
        for targets in (("Tone3000Native_Standalone",), ()):
            result = build_all(expected=1, targets=targets)
            self.assertIn("record SHA-256 mismatch", result.stdout + result.stderr)
            self.assertEqual(tampered.read_bytes(), b"tampered bundle record")
        tampered.write_bytes(PAYLOADS[LITE])
        extension = bundle_resource("AUv3") / FULL
        extension.write_bytes(b"tampered extension record")
        result = build_all(expected=1, targets=("Tone3000Native_AUv3",))
        self.assertIn("record SHA-256 mismatch", result.stdout + result.stderr)
        extension.write_bytes(PAYLOADS[FULL])

        # A pre-existing link must fail before any calibration copy,
        # even when the normal build graph is up to date.
        resource_dir = bundle_resource("Standalone")
        original = resource_dir.rename(fixture / "good resources")
        outside = fixture / "empty external directory"
        outside.mkdir()
        resource_dir.symlink_to(outside, target_is_directory=True)
        result = build_all(expected=1, targets=("Tone3000Native_Standalone",))
        self.assertIn("A2 calibration:", result.stdout + result.stderr)
        self.assertEqual(list(outside.iterdir()), [])
        resource_dir.unlink()
        original.rename(resource_dir)

        # Every format has its own previous generation. One can skip a
        # reconfigure and still retire its own approved pair later.
        larger = dict(PAYLOADS)
        for name, data in PAYLOADS.items():
            new_name = name.replace("17,7", "222,2")
            self.assertNotEqual(new_name, name)
            larger[new_name] = data + b"second"
            (inputs / new_name).write_bytes(larger[new_name])
        self.assertEqual(len(larger), 4)
        # An earlier generation that held a second pair can only be seeded with the
        # release-pair guard lifted; everything after this runs the real guard.
        unguarded = fixture / "python-unguarded"
        unguarded.write_text(
            f'#!/bin/sh\ncase "$2" in\n*/stage_a2_calibration.py) shift; shift; PYTHONPATH="{SCRIPT.parent}" exec "{sys.executable}" -B -c '
            f'"{UNGUARDED}" "$@";;\n*) exec "{sys.executable}" "$@";;\nesac\n')
        unguarded.chmod(0o755)
        configure(write_manifest_for(larger), Python3_EXECUTABLE=unguarded)
        build_all(targets=release)
        self.assertEqual(set(os.listdir(resource_dir)), set(larger))
        for name, data in larger.items():
            self.assertEqual((resource_dir / name).read_bytes(), data)
        # The real guard refuses that second pair outright.
        rejected = subprocess.run(
            ["cmake", "-S", fixture, "-B", fixture / "guarded", "-G", "Ninja",
             f"-DPython3_EXECUTABLE={sys.executable}", f"-DT3K_A2_CALIBRATION_MANIFEST={manifest}",
             f"-DT3K_A2_CALIBRATION_MANIFEST_SHA256={write_manifest_for(larger)}",
             f"-DT3K_A2_CALIBRATION_PROVIDER_BUILD={PROVIDER}"],
            text=True, capture_output=True, timeout=30)
        self.assertNotEqual(rejected.returncode, 0)
        self.assertIn("must be exactly", rejected.stdout + rejected.stderr)
        # Removed optional targets must not silently keep a revoked pair.
        configure(write_manifest_for(PAYLOADS), T3K_AAX_PREVIEW="OFF", T3K_MACOS_AUV3="OFF")
        omitted = build_all(expected=1, targets=("Tone3000Native_Standalone",))
        self.assertIn("Retired A2 bundle", omitted.stdout + omitted.stderr)
        old = build / "AAX/TONE3000 Native Preview.aaxplugin/Contents/Resources/A2Calibration"
        self.assertEqual(set(os.listdir(old)), set(larger))
        configure(write_manifest_for(PAYLOADS), T3K_AAX_PREVIEW="ON", T3K_MACOS_AUV3="ON")
        build_all()
        for format_name in extensions:
            bundle_resource(format_name)

        changed = dict(PAYLOADS)
        changed[FULL] = b"legitimate pin update"
        (inputs / FULL).write_bytes(changed[FULL])
        configure(write_manifest_for(changed))
        build_all(targets=release)
        build_all()
        for format_name in extensions:
            self.assertEqual((bundle_resource(format_name) / FULL).read_bytes(), changed[FULL])

        # Reconfiguring an enabled format to another product directory
        # must not forget the original, still populated release bundle.
        configure(write_manifest_for(changed), AAX_DIR="Moved AAX")
        build_all(targets=("Tone3000Native_AAX",))
        moved = build / "Moved AAX/TONE3000 Native Preview.aaxplugin"
        self.assertEqual((moved / "Contents/Resources/A2Calibration" / FULL).read_bytes(), changed[FULL])
        shutil.rmtree(moved)

        (inputs / LITE).unlink()
        missing_configure = subprocess.run(
            ["cmake", "-S", fixture, "-B", build,
             f"-DPython3_EXECUTABLE={sys.executable}",
             f"-DT3K_A2_CALIBRATION_MANIFEST={manifest}",
             f"-DT3K_A2_CALIBRATION_MANIFEST_SHA256={write_manifest_for(changed)}",
             f"-DT3K_A2_CALIBRATION_PROVIDER_BUILD={PROVIDER}"],
            text=True, capture_output=True, timeout=30,
        )
        self.assertNotEqual(missing_configure.returncode, 0)
        self.assertIn("No such file", missing_configure.stdout + missing_configure.stderr)

        for format_name in ("Standalone", "AU", "VST3", "CLAP"):
            shutil.rmtree(build / f"Tone3000Native_{format_name}.{extensions[format_name]}")
        configure(None,
                  T3K_A2_CALIBRATION_MANIFEST="",
                  T3K_A2_CALIBRATION_MANIFEST_SHA256="",
                  T3K_A2_CALIBRATION_PROVIDER_BUILD="",
                  T3K_AAX_PREVIEW="OFF", T3K_MACOS_AUV3="OFF")
        # Processor-only and direct renderer builds must still run the
        # retirement scanner after the calibrated mode is disabled.
        for target in ("Tone3000Native_Core", "tone3000-render-model"):
            retired = build_all(expected=1, targets=(target,))
            self.assertIn("Stale A2 calibration directory after opt-out",
                          retired.stdout + retired.stderr)
        stale = build_all(expected=1, targets=("Tone3000Native_Standalone",))
        self.assertIn("Stale A2 calibration directory after opt-out", stale.stdout + stale.stderr)

        # Isolate the removed optional targets. A stale AAX bundle must
        # not mask a missing audit for the extension or its host app.
        aax = build / "AAX/TONE3000 Native Preview.aaxplugin"
        parked = aax.rename(fixture / "parked.aaxplugin")
        for format_name in ("AUv3", "AUv3Host"):
            bundle = build / f"Tone3000Native_{format_name}.{extensions[format_name]}"
            stale = build_all(expected=1, targets=("Tone3000Native_Standalone",))
            self.assertIn(bundle.name, stale.stdout + stale.stderr)
            shutil.rmtree(bundle)
        parked.rename(aax)
        # The actual Pulp AAX output name and format subdirectory differ
        # from the CMake target name. It is now the only stale bundle.
        stale = build_all(expected=1, targets=("Tone3000Native_Standalone",))
        self.assertIn("Stale A2 calibration directory after opt-out", stale.stdout + stale.stderr)

        # Discard all staging metadata, including any old index.
        # The stale AAX product remains outside every current target.
        shutil.rmtree(build / "Tone3000A2Calibration")
        self.assertFalse((build / "Tone3000A2BundlePaths").exists())
        # CMake --fresh drops cached pins but retains the built bundles.
        fresh = subprocess.run(
            ["cmake", "--fresh", "-S", fixture, "-B", build, "-G", "Ninja",
             "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_DISABLE_FIND_PACKAGE_Python3=TRUE",
             "-DT3K_AAX_PREVIEW=OFF", "-DT3K_MACOS_AUV3=OFF"],
            text=True, capture_output=True, timeout=30,
        )
        self.assertEqual(fresh.returncode, 0, fresh.stderr)
        stale = build_all(expected=1, targets=("Tone3000Native_Standalone",))
        self.assertIn("Stale A2 calibration directory after opt-out", stale.stdout + stale.stderr)
        self.assertEqual((bundle_resource("AAX") / FULL).read_bytes(), changed[FULL])
        shutil.rmtree(build / "AAX/TONE3000 Native Preview.aaxplugin")
        build_all(targets=("Tone3000Native_Standalone",))


if __name__ == "__main__":
    unittest.main()
