"""Tests use synthetic bundles. No signing, installation or release evidence."""
import argparse
import hashlib
import io
import json
import os
import shutil
import subprocess
import sys
import tarfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from unittest.mock import patch

import a2_sdk_stamps as stamps
import test_a2_sdk_stamps as stamp_fixtures
import test_validate_v004 as fixtures
import validate_v004 as gate
import verify_sdk_v004 as sdk


def write(path, record):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(record))


class SDKFixture(stamp_fixtures.StampFixture):
    def setUp(self):
        fixture = fixtures.InstallerChecks()
        self.fixture = fixture
        self.addCleanup(fixture.doCleanups)
        fixture.setUp()
        args = self.args = fixture.args
        args.pulp_source = fixture.root / "pulp-source"
        args.sdk_prefix = fixture.root / "sdk"
        self.marker = args.sdk_prefix / "sdk-provenance.json"
        self.pins = args.sdk_prefix / "share/pulp/runtime-pins.json"
        self.vellum = args.sdk_prefix / "share/pulp/vellum-sdk/0.2.13/pulp-vellum-provenance.json"
        write(self.marker, dict(kind="release", distribution_eligible=True, source_git_dirty=False,
                                profile="official-release", build_profile="release", platform=sdk.PLATFORM,
                                features=dict(audio_probes=False, bridge_exec=False, tracing=False),
                                gpu_audio=dict(schema="pulp.sdk-gpu-audio-capabilities.v1",
                                               capabilities=dict(shared_provider=True, shared_convolver=True,
                                                                 exact_provider_proof=False)),
                                source_git_sha=args.pulp, sdk_version=args.sdk, ui_from_vellum=True))
        pins = sdk.read_record(fixture.record("AU"))["runtime_pins"]
        pins["dawn"] = {"commit": "6b" * 20}
        write(self.pins, pins)
        write(self.vellum, dict(schema="pulp.vellum-sdk-provenance.v1", source="pinned-release",
                                verified=True, tag="v0.2.13", version="0.2.13", manifest_sha256="6" * 64,
                                archive_sha256=args.vellum_archive_sha256, bundled=".", lock_tag="v0.2.13",
                                lock_sdk_digest=args.vellum_archive_sha256, lock_sdk_manifest_digest="6" * 64))
        write(args.pulp_source / "pulp.lock", {"vellum": {"tag": "v0.2.13", "sdk": {sdk.PLATFORM: {
            "digest": args.vellum_archive_sha256, "manifest_digest": "6" * 64}}}})
        self.provider = self.vellum.parent / "sdk/lib" / fixtures.PROVIDER
        self.provider.parent.mkdir(parents=True)
        self.provider.write_bytes(fixtures.provider_bytes())
        for relative, image in fixture.sdk_libraries.items():
            library = args.sdk_prefix / relative
            library.parent.mkdir(parents=True, exist_ok=True)
            library.write_bytes(image)
        self.setup_stamps(args.sdk_prefix / "lib/libpulp-gpu-audio.a", args.pulp, pins["dawn"]["commit"])
        # Exercise the real symbol reader, substituting only the Apple tool output.
        apple = patch.object(stamps, "_run", side_effect=self.apple)
        self.apple_calls = apple.start()
        self.addCleanup(apple.stop)
        self.pack_sdk()
        self.dirty = False
        self.tag = args.pulp
        self.index = "H tracked\0"

    def pack_sdk(self):
        with tarfile.open(self.args.sdk_archive, "w:gz") as tar:
            tar.add(self.args.sdk_prefix, arcname="pulp-sdk")
        self.args.sdk_archive_sha256 = hashlib.sha256(self.args.sdk_archive.read_bytes()).hexdigest()
        self.fixture.pin_fixture()

    def fake_sdk_run(self, *command):
        args = self.args
        if command[0] == "git":
            if "--show-toplevel" in command:
                return str(command[2])
            if "status" in command:
                self.assertEqual(command[3:5], ("--no-optional-locks", "status"))
                self.assertIn("--ignored=matching", command)
                self.assertIn("--untracked-files=normal", command)
                self.assertIn("--ignore-submodules=none", command)
                return " M source.cpp" if self.dirty else ""
            if command[3] == "ls-files":
                self.assertEqual(command[4:], ("-v", "-z"))
                return self.index
            if "--verify" in command:
                return self.tag
            return args.source if command[2] == sdk.SOURCE else args.pulp
        self.assertEqual(command, (sys.executable, "-B", args.pulp_source / "tools/scripts/sdk_provenance.py",
                                   "verify", "--prefix", args.sdk_prefix, "--platform", "darwin-arm64",
                                   "--source-sha", args.pulp))
        return "OK"


class SDKChecks(SDKFixture):
    def check(self, **kwargs):
        with patch.object(gate, "run", side_effect=self.fake_sdk_run) as calls, patch("builtins.print"):
            verified = sdk.verify(self.args, **kwargs)
        self.assertTrue(any("verify" in call.args for call in calls.call_args_list))
        return verified

    def test_accepts_clean_sources_and_exact_provider_and_pins(self):
        with patch.object(stamps, "verify_archive", wraps=stamps.verify_archive) as verify:
            verified = self.check()
        verify.assert_called_once_with(self.args.sdk_prefix / "lib/libpulp-gpu-audio.a",
                                       self.args.pulp, sdk.read_record(self.pins)["dawn"]["commit"],
                                       expected_sha256=hashlib.sha256(self.archive.read_bytes()).hexdigest())
        self.assertEqual(verified.sdk_hash, self.args.sdk_archive_sha256)
        self.assertEqual(verified.vellum_hash, self.args.vellum_archive_sha256)
        self.assertEqual(verified.provider_name, self.provider.name)
        self.assertEqual(verified.provider_bytes, self.provider.read_bytes())
        self.assertEqual(verified.runtime_pins, sdk.read_record(self.pins))

    def test_rejects_stale_source_even_with_matching_archive_digest(self):
        self.setup_stamps(self.archive, "3" * 40, self.dawn)
        self.pack_sdk()
        with self.assertRaisesRegex(stamps.VerificationError, stamps.SOURCE_SYMBOL):
            self.check()

    def test_dawn_stamp_must_match_the_verified_runtime_pin(self):
        pins = sdk.read_record(self.pins)
        pins["dawn"]["commit"] = "4" * 40
        write(self.pins, pins)
        self.pack_sdk()
        for diagnostic in (False, True):
            with self.subTest(diagnostic=diagnostic), \
                    self.assertRaisesRegex(stamps.VerificationError, stamps.DAWN_SYMBOL):
                self.check(diagnostic_only=diagnostic)

    def test_requires_both_stamp_symbols_even_when_text_is_present(self):
        original = self.nm.splitlines(keepends=True)
        for symbol in (stamps.SOURCE_SYMBOL, stamps.DAWN_SYMBOL):
            self.nm = "".join(line for line in original if symbol not in line)
            with self.subTest(symbol=symbol), self.assertRaisesRegex(stamps.VerificationError, symbol):
                self.check()

    def test_requires_runtime_source_and_dawn_commit(self):
        original = sdk.read_record(self.pins)
        missing_source = dict(original["pulp"])
        del missing_source["source_git_sha"]
        invalid = [{"pulp": original["pulp"]}, {"dawn": original["dawn"]}, dict(original, pulp=missing_source)]
        invalid.extend(dict(original, dawn=value) for value in (
            None, [], {}, {"commit": None}, {"commit": 123}, {"commit": "bad"}, {"commit": "0" * 40}))
        for pins in invalid:
            write(self.pins, pins)
            self.pack_sdk()
            with self.subTest(pins=pins), self.assertRaisesRegex(ValueError, "runtime pins|Dawn SHA"):
                self.check()
        self.apple_calls.assert_not_called()

    def test_stamp_check_follows_tree_and_tagged_verification(self):
        self.archive.write_bytes(self.archive.read_bytes() + b"extra")
        with self.assertRaisesRegex(ValueError, "invalid SDK file"):
            self.check()
        self.apple_calls.assert_not_called()
        self.pack_sdk()

        def reject(*command):
            if "verify" in command:
                raise subprocess.CalledProcessError(1, command)
            return self.fake_sdk_run(*command)

        with patch.object(gate, "run", side_effect=reject), patch("builtins.print"), \
                self.assertRaises(subprocess.CalledProcessError):
            sdk.verify(self.args)
        self.apple_calls.assert_not_called()

    def test_rejects_identical_archive_replacement_during_stamp_check(self):
        def replace(command, fd):
            if "-gU" in command:
                replacement = self.fixture.root / "replacement.a"
                shutil.copy2(self.archive, replacement)
                replacement.replace(self.archive)
            return self.apple(command)

        self.apple_calls.side_effect = replace
        with self.assertRaisesRegex(stamps.VerificationError, "archive changed"):
            self.check()

    def test_dawn_commit_is_bound_to_frozen_tar_during_prefix_swap(self):
        # Simulate a different extracted view only during the pin lookup.
        # The frozen tar must determine which Dawn revision inspectors use.
        original = sdk.read_record
        def alternate(path):
            value = original(path)
            if path == self.pins:
                value["dawn"]["commit"] = "4" * 40
            return value
        with patch.object(sdk, "read_record", side_effect=alternate):
            result = self.check()
        self.assertEqual(result.runtime_pins, original(self.pins))

    def test_frozen_pins_reject_duplicate_and_nonfinite_values(self):
        valid = self.pins.read_bytes()
        for field in (b'"dawn": {},', b'"x": NaN,', b'"x": 1e400,'):
            self.pins.write_bytes(b'{' + field + valid[1:])
            self.pack_sdk()
            with self.subTest(field=field), self.assertRaises(ValueError):
                self.check()
        self.apple_calls.assert_not_called()

    def test_inspected_bytes_match_the_frozen_sdk_tar(self):
        inspect = stamps.verify_archive

        def different_library(*args, **kwargs):
            self.archive.write_bytes(self.archive.read_bytes() + b"unverified")
            return inspect(*args, **kwargs)

        with patch.object(stamps, "verify_archive", side_effect=different_library), \
                self.assertRaisesRegex(stamps.VerificationError, "differs from verified SDK archive"):
            self.check()
        self.apple_calls.assert_not_called()

    def test_only_exact_historical_diagnostics_can_inspect_an_unstamped_sdk(self):
        self.archive.write_bytes(self.fixture.sdk_libraries["lib/libpulp-gpu-audio.a"])
        pins = sdk.read_record(self.pins)
        del pins["dawn"]
        write(self.pins, pins)
        self.pack_sdk()
        historical = gate.APPROVED_SDK
        with patch.object(gate, "DIAGNOSTIC_SDKS", frozenset({historical})), \
                patch.object(gate, "APPROVED_SDK", None):
            self.check(diagnostic_only=True)
            with self.assertRaisesRegex(ValueError, "approved SDK"):
                self.check()
            self.args.pulp = "7" * 40
            with self.assertRaisesRegex(ValueError, "approved SDK"):
                self.check(diagnostic_only=True)
        self.apple_calls.assert_not_called()

    def test_diagnostic_only_selects_local_pin_mode(self):
        with patch.object(gate, "verify_archives", wraps=gate.verify_archives) as verify:
            self.check(diagnostic_only=True)
        self.assertFalse(verify.call_args.kwargs["release"])

    def test_staging_parser_and_default_api_cannot_inherit_diagnostics(self):
        parser = argparse.ArgumentParser(allow_abbrev=False)
        sdk.add_sdk_arguments(parser)
        self.assertNotIn("--diagnostic-only", parser.format_help())
        self.assertNotIn("--release-version", parser.format_help())
        self.args.diagnostic_only = True
        with patch.object(gate, "APPROVED_SDK", None), self.assertRaisesRegex(ValueError, "approved SDK"):
            self.check()

    def test_cli_selects_release_pin_and_distinguishes_inspection(self):
        argv = []
        for key in ("source", "pulp", "pulp_source", "sdk", "sdk_prefix", "sdk_archive",
                    "sdk_archive_sha256", "vellum_version", "vellum_archive", "vellum_archive_sha256"):
            argv.extend(["--" + key.replace("_", "-"), str(getattr(self.args, key))])
        successor = [*argv, "--release-version", "0.0.5"]
        with patch.object(gate, "run", side_effect=self.fake_sdk_run), redirect_stderr(io.StringIO()):
            with redirect_stdout(io.StringIO()) as output:
                sdk.main(argv)
            self.assertIn("PASS: release SDK", output.getvalue())
            for flags in ([], ["--diagnostic-only"]):
                with self.subTest(flags=flags), self.assertRaisesRegex(
                        SystemExit, "approved SDK pin for installer 0.0.5"):
                    sdk.main([*successor, *flags])
            with self.fixture.successor_sdk_approval(), redirect_stdout(io.StringIO()) as output:
                sdk.main(successor)
            self.assertIn("PASS: release SDK", output.getvalue())
            with self.fixture.successor_sdk_approval(), redirect_stdout(io.StringIO()) as output:
                sdk.main([*successor, "--diagnostic-only"])
            self.assertIn("No release authority", output.getvalue())
            self.assertNotIn("PASS", output.getvalue())
        with redirect_stderr(io.StringIO()) as error, self.assertRaises(SystemExit) as raised:
            sdk.main([*argv, "--release-version", "0.0.6"])
        self.assertEqual(raised.exception.code, 2)
        self.assertIn("invalid choice", error.getvalue())

    @unittest.skipUnless(os.environ.get("PULP_SOURCE"), "set the approved Pulp source and tag pins for release")
    def test_real_tagged_verifier_accepts_complete_fixture_and_rejects_stale_gpu_receipt(self):
        # Keep this an independent consumer test. Read the tagged scripts and schema
        # from Git, never the active checkout or a locally installed verifier.
        repo = os.environ["PULP_SOURCE"]
        version = os.environ["PULP_SDK_VERSION"]
        self.assertIsNotNone(gate.RELEASE_VERSION.fullmatch(version))
        tag = f"refs/tags/v{version}"
        commit = gate.run("git", "-C", repo, "rev-parse", "--verify", tag + "^{commit}").strip()
        self.assertEqual(commit, os.environ["PULP_SOURCE_SHA"])

        def tagged(relative):
            return subprocess.check_output(["git", "-C", repo, "show", f"{commit}:{relative}"])

        args = self.args
        root = args.sdk_prefix
        scripts = args.pulp_source / "tools/scripts"
        scripts.mkdir(parents=True)
        for name in ("sdk_provenance.py", "sdk_capability_handoff.py", "json_schema_lite.py",
                     "release_product_matrix.json"):
            (scripts / name).write_bytes(tagged("tools/scripts/" + name))
        (root / "version.txt").write_text(args.sdk)
        (root / "sdk_build_type.txt").write_text("Release")
        header = root / "include/pulp/runtime/build_info.hpp"
        header.parent.mkdir(parents=True)
        header.write_text(f"""#pragma once
#include <string_view>
namespace pulp::runtime {{
inline constexpr std::string_view kBuildType = "Release";
inline constexpr std::string_view kBuildIso8601 = "2026-01-01T00:00:00Z";
inline constexpr std::string_view kGitSha = "{args.pulp[:7]}";
inline constexpr bool kGitDirty = false;
inline constexpr std::string_view kSdkVersion = "{args.sdk}";
inline constexpr std::string_view kStampLabel = "synthetic test fixture";
}}
""")
        config = root / "lib/cmake/Pulp/PulpConfig.cmake"
        config.parent.mkdir(parents=True)
        config.write_text("""set(PULP_SDK_UI_FROM_VELLUM "ON")
set(PULP_GPU_AUDIO_CAPABILITY_SCHEMA "1")
set(PULP_GPU_AUDIO_HAS_DAWN_SHARED_IO "ON")
set(PULP_GPU_AUDIO_SHARED_CONVOLVER_ENABLED "ON")
set(PULP_GPU_AUDIO_EXACT_PROVIDER_PROOF_ENABLED "OFF")
""")
        shared = self.pins.parent
        schema = "agent-capability-handoff.schema.json"
        (shared / schema).write_bytes(tagged("docs/status/" + schema))
        write(shared / "agent-capabilities.json", {"schema": "fixture.v1"})
        write(shared / "agent-capabilities.schema.json", {"type": "object", "required": ["schema"]})
        subprocess.run([sys.executable, "-B", "-c", """
import json, sys
from pathlib import Path
from sdk_capability_handoff import HANDOFF_PATH, build_handoff
root = Path(sys.argv[1])
handoff = build_handoff(root, sdk_source_sha=sys.argv[2], platform=sys.argv[3], expected_importer_runtime_paths=None)
(root / HANDOFF_PATH).write_text(json.dumps(handoff))
""", root, args.pulp, sdk.PLATFORM], cwd=scripts, check=True)

        def hashes(*paths):
            return {p.relative_to(root).as_posix(): hashlib.sha256(p.read_bytes()).hexdigest() for p in paths}

        gpu = root / "lib/libpulp-gpu-audio.a"
        marker = sdk.read_record(self.marker)
        marker.update(schema="pulp.sdk-provenance.v1", build_type="Release", source_git_ref="v" + args.sdk,
                      integrity=dict(schema="pulp.sdk-integrity.v1", algorithm="sha256", files=hashes(config, self.vellum)))
        marker["features"]["inspector"] = True
        marker["gpu_audio"]["files"] = hashes(config, gpu)
        write(self.marker, marker)
        self.pack_sdk()
        with patch.object(sdk, "verify_sources"), patch("builtins.print"):
            sdk.verify(args)
            gpu.write_bytes(gpu.read_bytes() + b"stale")
            self.pack_sdk()
            with self.assertRaises(subprocess.CalledProcessError) as failure:
                sdk.verify(args)
            self.assertEqual(failure.exception.cmd[2], scripts / "sdk_provenance.py")

    def test_rejects_checkout_subdirectory(self):
        self.args.pulp_source = self.args.pulp_source / "subdir"
        self.args.pulp_source.mkdir()
        with patch.object(sdk, "SOURCE", self.args.pulp_source), \
                patch.object(gate, "run", return_value=str(self.args.pulp_source.parent)), \
                self.assertRaisesRegex(ValueError, "checkout root"):
            sdk.verify_sources(self.args)

    def test_rejects_duplicate_or_nonfinite_values_in_records(self):
        for record in ('{"a":1,"a":2}', '{"a":NaN}', '{"a":1e1000}', '[]'):
            self.pins.write_text(record)
            with self.subTest(record=record), self.assertRaises(ValueError):
                sdk.read_record(self.pins)

    def test_rejects_symlinked_prefix_and_hardlinked_inputs(self):
        original = self.args.sdk_prefix
        self.args.sdk_prefix = self.fixture.root / "alias"
        self.args.sdk_prefix.symlink_to(original, target_is_directory=True)
        with self.assertRaisesRegex(ValueError, "regular Pulp SDK prefix"):
            self.check()
        self.args.sdk_prefix = original
        os.link(self.marker, self.fixture.root / "marker")
        with self.assertRaisesRegex(ValueError, "invalid SDK file"):
            self.check()

    def test_rejects_dirty_sources_and_mismatched_tag(self):
        self.dirty = True
        with self.assertRaisesRegex(ValueError, "clean"):
            self.check()
        self.dirty = False
        self.tag = "0" * 40
        with self.assertRaisesRegex(ValueError, "release tag"):
            self.check()

    def test_rejects_held_release_before_running_tools(self):
        self.args.sdk = "1.312.0"
        with patch.object(gate, "run") as call, self.assertRaisesRegex(ValueError, "held Pulp SDK"):
            sdk.verify(self.args)
        call.assert_not_called()

    def test_rejects_hidden_index_entries_without_splitting_filenames(self):
        self.index = "H file\nwith a line break\0"
        self.check()
        for flag in ("h", "S", "s"):
            self.index = f"H file\0{flag} source.cpp\0"
            with self.subTest(flag=flag), self.assertRaisesRegex(ValueError, "index"):
                self.check()

    def test_directory_slashes_in_tar_do_not_hide_duplicate_members(self):
        with tarfile.open(self.args.sdk_archive, "w:gz") as archive:
            archive.add(self.args.sdk_prefix, arcname="pulp-sdk/")
            archive.add(self.args.sdk_prefix / "share", arcname="pulp-sdk/share/", recursive=False)
        with self.args.sdk_archive.open("rb") as archive:
            with self.assertRaisesRegex(ValueError, "duplicate or missing SDK member"):
                sdk.verify_sdk_tree(self.args.sdk_prefix, archive)

    def test_rejects_runtime_pins_inconsistent_with_verified_release(self):
        original = self.pins.read_bytes()
        for key, value in (("sdk_version", "0.0.0"), ("source_git_sha", "3" * 40),
                           ("source_git_dirty", 0), ("build_type", "Debug")):
            pins = json.loads(original)
            pins["pulp"][key] = value
            write(self.pins, pins)
            self.pack_sdk()
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, "runtime pins"):
                self.check()

    def test_rejects_provider_with_a_forbidden_marker(self):
        self.fixture.pack_vellum([fixtures.PROVIDER], fixtures.provider_bytes(content=b"PULP_TEST_POINTER_DRAG"))
        self.args.vellum_archive_sha256 = hashlib.sha256(self.args.vellum_archive.read_bytes()).hexdigest()
        self.fixture.pin_fixture()
        with self.assertRaisesRegex(ValueError, "forbidden marker"):
            self.check()

    def test_unapproved_archive_or_tampered_install(self):
        original = self.args.sdk_archive.read_bytes()
        self.args.sdk_archive.write_bytes(original + b"changed")
        with self.assertRaisesRegex(ValueError, "archive SHA-256 mismatch"):
            self.check()
        self.args.sdk_archive.write_bytes(original)
        self.marker.write_bytes(self.marker.read_bytes().replace(b"9.9.9", b"9.9.8"))
        with self.assertRaisesRegex(ValueError, "changed SDK file"):
            self.check()

    def test_rejects_extra_and_missing_prefix_members(self):
        extra = self.args.sdk_prefix / "extra.txt"
        extra.write_text("extra")
        with self.assertRaisesRegex(ValueError, "extra SDK files"):
            self.check()
        extra.unlink()
        self.provider.unlink()
        with self.assertRaisesRegex(ValueError, "missing SDK member"):
            self.check()

    def test_swapping_the_file_after_hashing_cannot_authorize_a_different_prefix(self):
        def substitute(_):
            self.provider.write_bytes(fixtures.provider_bytes(content=b"replacement data"))
            self.pack_sdk()

        with patch.object(sdk, "verify_sources", side_effect=substitute), \
                self.assertRaisesRegex(ValueError, "(invalid|changed) SDK file"):
            self.check()

    def test_rejects_a_dirty_or_moved_checkout_after_tagged_verification(self):
        for root in (sdk.SOURCE, self.args.pulp_source):
            for change in ("dirty", "moved"):
                checked = False

                def run(*command):
                    nonlocal checked
                    result = self.fake_sdk_run(*command)
                    if "verify" in command:
                        checked = True
                    if checked and command[:3] == ("git", "-C", root):
                        if change == "dirty" and "status" in command:
                            return " M changed.cpp"
                        if change == "moved" and command[-1] == "HEAD":
                            return "f" * 40
                    return result

                with self.subTest(root=root, change=change), patch.object(gate, "run", side_effect=run), \
                        patch("builtins.print"), self.assertRaisesRegex(ValueError, "source must be clean"):
                    sdk.verify(self.args)

    def test_unrelated_sibling_creation_does_not_invalidate_the_sdk(self):
        verify_release = sdk.verify_sdk_release

        def concurrent_output(args, vellum_hash, pins):
            (args.sdk_prefix.parent / "other-build").mkdir()
            (args.sdk_prefix.parent / "other.log").write_text("unrelated")
            return verify_release(args, vellum_hash, pins)

        with patch.object(sdk, "verify_sdk_release", side_effect=concurrent_output):
            self.check()

    def test_rejects_mutation_or_identical_replacement_during_tagged_verification(self):
        prefix = self.args.sdk_prefix
        library = prefix / "lib/libpulp-format-core.a"
        original = library.read_bytes()
        for change in ("mutate", "restore", "replace"):
            def run(*command):
                result = self.fake_sdk_run(*command)
                if "verify" in command:
                    if change == "replace":
                        moved = prefix.with_name("original")
                        prefix.rename(moved)
                        shutil.copytree(moved, prefix)
                    else:
                        library.write_bytes(b"m" * len(original))
                        if change == "restore":
                            library.write_bytes(original)
                return result

            with self.subTest(change=change), patch.object(gate, "run", side_effect=run), \
                    patch("builtins.print"), self.assertRaisesRegex(ValueError, "changed SDK file|SDK prefix changed"):
                sdk.verify(self.args)
            library.write_bytes(original)

    def test_sdk_files_and_directories_require_exact_archive_permissions(self):
        for path in (self.marker, self.pins.parent, self.args.sdk_prefix):
            original = path.stat().st_mode & 0o7777
            path.chmod(original ^ 0o020)
            try:
                with self.subTest(path=path), self.assertRaisesRegex(ValueError, "SDK mode"):
                    self.check()
            finally:
                path.chmod(original)

    def test_source_install_cannot_be_promoted(self):
        marker = sdk.read_record(self.marker)
        marker.update(kind="source-install", distribution_eligible=False)
        write(self.marker, marker)
        self.pack_sdk()
        with self.assertRaisesRegex(ValueError, "official release SDK"):
            self.check()

    def test_provider_subtype_is_checked_before_building(self):
        image = bytearray(fixtures.provider_bytes())
        image[8] = 2  # CPU_SUBTYPE_ARM64E
        self.fixture.pack_vellum([fixtures.PROVIDER], bytes(image))
        self.args.vellum_archive_sha256 = hashlib.sha256(self.args.vellum_archive.read_bytes()).hexdigest()
        self.fixture.pin_fixture()
        with self.assertRaisesRegex(ValueError, "arm64 Vellum provider layout"):
            self.check()

    def test_sdk_must_match_vellum_including_original_signature_bytes(self):
        self.provider.write_bytes(fixtures.provider_bytes(signature=b"changed signature"))
        self.pack_sdk()
        with self.assertRaisesRegex(ValueError, "Pulp SDK provider differs from Vellum archive"):
            self.check()

    def test_release_profile_and_disabled_feature_evidence_are_required(self):
        original = self.marker.read_bytes()
        for field, value in (("profile", "development"), ("build_profile", None),
                             ("platform", "darwin-x64"), ("audio_probes", 0),
                             ("bridge_exec", "false"), ("tracing", None)):
            current = json.loads(original)
            section = current if field in current else current["features"]
            if value is None:
                del section[field]
            else:
                section[field] = value
            write(self.marker, current)
            self.pack_sdk()
            with self.subTest(field=field), self.assertRaisesRegex(ValueError, "official release SDK"):
                self.check()

    def test_shared_provider_required_even_for_a_distributable_sdk(self):
        original = sdk.read_record(self.marker)
        receipt = original["gpu_audio"]
        caps = receipt["capabilities"]
        invalid = [None, {}, dict(receipt, schema="unknown"), dict(receipt, capabilities=None),
                   dict(receipt, capabilities={})]
        for value in (False, 1, "true"):
            invalid.append(dict(receipt, capabilities=dict(caps, shared_provider=value)))
        for bad in invalid:
            marker = dict(original, gpu_audio=bad)
            if bad is None:
                del marker["gpu_audio"]
            write(self.marker, marker)
            self.pack_sdk()
            with self.subTest(receipt=bad), self.assertRaisesRegex(ValueError, "shared GPU provider"):
                self.check()

    def test_shared_provider_does_not_require_the_separate_convolver_or_pulp_owned_dawn(self):
        marker = sdk.read_record(self.marker)
        marker["gpu_audio"]["capabilities"].update(shared_convolver=False, exact_provider_proof=False)
        write(self.marker, marker)
        self.pack_sdk()
        self.check()

    def test_conflicting_root_archive_digest_cannot_be_overridden(self):
        write(self.marker, dict(sdk.read_record(self.marker), archive_sha256="0" * 64))
        self.pack_sdk()
        with self.assertRaisesRegex(ValueError, "SDK marker archive"):
            self.check()

    def test_second_vellum_directory_is_rejected_even_without_a_record(self):
        (self.vellum.parent.parent / "0.2.12").mkdir()
        self.pack_sdk()
        with self.assertRaisesRegex(ValueError, "one regular Vellum"):
            self.check()

    def test_symlinked_vellum_paths_in_the_archive_are_rejected(self):
        for path in (self.vellum, self.vellum.parent, self.vellum.parent.parent):
            target = self.args.sdk_prefix / "other"
            path.rename(target)
            try:
                path.symlink_to(target, target_is_directory=target.is_dir())
                self.pack_sdk()
                with self.subTest(path=path), self.assertRaisesRegex(ValueError, "invalid or duplicate Pulp SDK member"):
                    self.check()
            finally:
                path.unlink()
                target.rename(path)

    def test_bundled_vellum_must_restate_its_locked_identity(self):
        original = sdk.read_record(self.vellum)
        for field, stale in (("bundled", "other"), ("lock_tag", "v0.2.12"),
                             ("lock_sdk_digest", "0" * 64), ("lock_sdk_manifest_digest", "1" * 64)):
            for replacement in (None, stale):
                record = dict(original)
                if replacement is None:
                    del record[field]
                else:
                    record[field] = replacement
                write(self.vellum, record)
                self.pack_sdk()
                with self.subTest(field=field, value=replacement), self.assertRaisesRegex(ValueError, "Pulp release lock"):
                    self.check()

    def test_matching_malformed_vellum_manifest_hash_is_rejected(self):
        lock = self.args.pulp_source / "pulp.lock"
        pinned = sdk.read_record(lock)
        pinned["vellum"]["sdk"][sdk.PLATFORM]["manifest_digest"] = "invalid"
        write(lock, pinned)
        write(self.vellum, dict(sdk.read_record(self.vellum), manifest_sha256="invalid",
                                lock_sdk_manifest_digest="invalid"))
        self.pack_sdk()
        with self.assertRaisesRegex(ValueError, "Pulp release lock"):
            self.check()

    def test_vellum_must_match_pinned_release(self):
        self.fixture.pack_vellum([fixtures.PROVIDER, "other.dylib"])
        self.args.vellum_archive_sha256 = hashlib.sha256(self.args.vellum_archive.read_bytes()).hexdigest()
        self.fixture.pin_fixture()
        with self.assertRaisesRegex(ValueError, "Pulp release lock"):
            self.check()


if __name__ == "__main__":
    unittest.main()
