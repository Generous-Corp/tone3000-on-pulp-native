#!/usr/bin/env python3
"""Exercise the factory comparison driver with synthetic renderer output."""
import json
from pathlib import Path
import plistlib
import runpy
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch
import wave


driver = runpy.run_path(str(Path(__file__).with_name("compare-vst3-releases.py")))


def factory_pair(*, branch=False, legacy=False):
    """Minimal schema-1 factory state, converted by the same tool as real fixtures."""
    reader = driver["converter"]()
    raw = (b"T3KPreset\0\x01\x01schemaVersion\0\x01\x05\x01\x01\0\0\0\x01\x02"
           b"Params\0\0\0ChainSnapshot\0\0\x01\x01ChainBlocks\0\0\0")
    if branch:
        raw = raw.split(b"ChainSnapshot\0")[0] + (
            b"ChainSnapshot\0\x01\x03stereoEnabled\0\x01\x01\x02branched\0\x01\x01\x02"
            b"branchSide\0\x01\x07\x05right\0\x01\x03ChainBlocks\0\0\0"
            b"HeadChainBlocks\0\0\0RightChainBlocks\0\0\0")
    return (reader.upstream_vst3_state(raw, 0),
            reader.native_preset(reader.read_node(raw)[0], legacy_branch_input=legacy))


def render_wav(path, rate, frames, delta=0.0):
    samples = [0.125, -0.125] * frames
    samples[-1] += delta
    data = struct.pack(f"<{len(samples)}f", *samples)
    header = struct.pack("<4sI8sIHHIIHH4sI", b"RIFF", len(data) + 36, b"WAVEfmt ",
                         16, 3, 2, rate, rate * 8, 8, 32, b"data", len(data))
    path.write_bytes(header + data)


class FactoryComparisonTest(unittest.TestCase):
    def exercise(self, rate=48000, frames=257, delta=0.0, change_repeat=False,
                 render_rate=None, render_frames=None, float_input=False, missing_timing=False,
                 timings=None, paced=None, report_instances=None, bad_slot=None, latency=0,
                 priority=31, dry=False, port_latency=None, misses=0, overruns=0, gpu=False,
                 different_solo=False, solo_status=None, mismatch_port_preset=False,
                 change_resource=None, offline_status=None, paced_change=0.0,
                 mutate_offline=None, solo_misses=0, input_name="source.wav",
                 branch=False, legacy=False, version="0.0.5"):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            host, state, preset = (root / name for name in ("host", "upstream.state", "port.tonepreset"))
            for path in (host, state, preset):
                path.write_bytes(path.name.encode())
            upstream, converted = factory_pair(branch=branch, legacy=legacy)
            state.write_bytes(upstream)
            converted = converted.replace(b"T3R1", b"T3G1T3R1") if gpu else converted
            preset.write_bytes(converted + (b"mismatch" if mismatch_port_preset else b""))
            bundles = [root / f"{name}.vst3" for name in ("upstream", "port")]
            for bundle in bundles:
                contents = bundle / "Contents"
                (contents / "MacOS").mkdir(parents=True)
                (contents / "Info.plist").write_bytes(plistlib.dumps({
                    "CFBundleExecutable": "module", "CFBundleShortVersionString": "0.0.14" if bundle == bundles[0] else version,
                    "CFBundleVersion": "12"}))
                (contents / "MacOS" / "module").write_bytes(bundle.name.encode())
            source = root / input_name
            if float_input:
                render_wav(source, rate, frames)
            else:
                with wave.open(str(source), "wb") as stream:
                    stream.setparams((2, 2, rate, 0, "NONE", ""))
                    stream.writeframes(struct.pack("<hh", 4096, -4096) * frames)
            output = root / "summary"
            offline = root / "offline"
            modes = []
            phase = ["offline"]
            expected_slots = paced

            def render(cmd, **kwargs):
                upstream = "--state" in cmd
                modes.append("upstream" if upstream else "port")
                if change_resource == "during" and len(modes) == 2:
                    (bundles[1] / "Contents/extra").write_bytes(b"changed")
                self.assertEqual(cmd[1], state if upstream else preset)
                error = 0 if upstream or (change_repeat and len(modes) == 3) else delta
                if float_input and not dry:
                    error += 0.03
                if phase[0] == "paced":
                    error += paced_change
                if paced and "--pace" in cmd:
                    self.assertEqual(cmd[cmd.index("--pace") + 1], "on")
                    self.assertEqual(cmd[cmd.index("--instances") + 1], str(expected_slots))
                    lag = latency if upstream or port_latency is None else port_latency
                    count = solo_misses if phase[0] == "solo" else (misses if len(modes) == 1 else 0)
                    rows = [f"host_latency_samples={lag}", f"callback_overruns={overruns}",
                            f"scheduled_deadline_misses={count} max_callback_start_delay_ns=20"]
                    for i in range(1, expected_slots):
                        if i == 1 and bad_slot == "missing":
                            continue
                        diff = 1e-6 if i == 1 and bad_slot == "audio" else 0
                        slot_lag = lag + int(i == 1 and bad_slot == "latency")
                        rows.append(f"vst3_slot index={i} latency_samples={slot_lag} max_difference={diff}")
                    kwargs["stdout"].write(("\n".join(rows) + "\n").encode())
                    cmd[cmd.index("--thread-report") + 1].write_text(json.dumps({
                        "nice": 0, "darwin_background": 0,
                        "threads": [{"render": True, "name": "renderer", "priority": priority,
                                     "qos": "default"}]}))
                    if different_solo and phase[0] == "paced" and expected_slots == 4:
                        error += 0.01
                else:
                    self.assertNotIn("--pace", cmd)
                render_wav(cmd[3], render_rate or rate, render_frames or frames, error)
                cmd[4].write_text(timings if timings is not None else
                                  "13000\n" * ((frames + 127) // 128 - int(missing_timing)))
                reported_instances = report_instances if report_instances is not None else (
                    expected_slots if phase[0] != "offline" and expected_slots is not None else 1)
                cmd[cmd.index("--metrics") + 1].write_text(json.dumps({
                    "render_process_cpu_us": 500, "postrender_rss_bytes": 1024,
                    "plugin_load_us": 12, "plugin_instance_count": reported_instances,
                    "process_peak_rss_bytes": 2048}))

            base = [sys.argv[0], *map(str, (host, *bundles, state, preset, source))]
            offline_args = [*base, str(offline), "--rounds", "1"]
            with patch.object(sys, "argv", offline_args), patch("subprocess.run", side_effect=render):
                driver["main"]()
            self.assertEqual(modes, ["upstream", "port", "port", "upstream"])
            if offline_status is not None:
                offline_summary = json.loads((offline / "summary.json").read_text())
                offline_summary.update(offline_status)
                (offline / "summary.json").write_text(json.dumps(offline_summary) + "\n")
            if mutate_offline == "wav":
                render_wav(offline / "1-1-upstream.wav", rate, frames, 0.01)
            elif mutate_offline == "missing":
                (offline / "1-1-upstream.wav").unlink()
            elif mutate_offline == "extra":
                render_wav(offline / "extra.wav", rate, frames)
            elif mutate_offline == "all":
                for wav in offline.glob("*.wav"):
                    render_wav(wav, rate, frames, 0.04)
            elif mutate_offline == "summary":
                (offline / "summary.json").write_text("{}\n")

            phase[0] = "solo"
            modes.clear()
            argv = [*base, str(output), "--rounds", "1"]
            if paced:
                argv.extend(["--paced-instances", str(paced)])
            if paced == 4:
                solo = root / "solo"
                expected_slots = 1
                solo_args = [*base, str(solo), "--rounds", "1", "--paced-instances", "1",
                             "--offline-reference", str(offline)]
                with patch.object(sys, "argv", solo_args), patch("subprocess.run", side_effect=render):
                    driver["main"]()
                if solo_status is not None:
                    solo_summary = json.loads((solo / "summary.json").read_text())
                    solo_summary.update(solo_status)
                    (solo / "summary.json").write_text(json.dumps(solo_summary) + "\n")
                if change_resource == "between":
                    (bundles[1] / "Contents/extra").write_bytes(b"changed")
                expected_slots = 4
                argv.extend(["--single-reference", str(solo)])
            phase[0] = "paced"
            modes.clear()
            if paced:
                argv.extend(["--offline-reference", str(offline)])
            with patch.object(sys, "argv", argv), patch("subprocess.run", side_effect=render):
                code = driver["main"]()
            self.assertEqual(modes, ["upstream", "port", "port", "upstream"])
            return code, json.loads((output / "summary.json").read_text())

    def test_exact_match_preserves_input_rate_and_frames(self):
        for rate in (44100, 48000, 96000):
            with self.subTest(rate=rate):
                code, summary = self.exercise(rate=rate, float_input=rate == 48000)
                self.assertEqual(code, 0)
                self.assertEqual(summary["settings"]["sample_rate"], rate)
                self.assertEqual(summary["settings"]["input_frames"], 257)
                self.assertIsNone(summary["audio"]["peak_residual_dbfs"])
                self.assertEqual(summary["audio"]["outside_tolerance_samples"], 0)

    def test_final_right_sample_uses_dbfs_and_the_existing_tolerance(self):
        for delta, expected, dbfs in [(2 ** -16, 0, -96.329599), (2 ** -12, 1, -72.247199)]:
            with self.subTest(delta=delta):
                code, summary = self.exercise(delta=delta)
                self.assertEqual(code, expected)
                self.assertEqual(summary["audio"]["peak_frame"], 256)
                self.assertAlmostEqual(summary["audio"]["peak_residual_dbfs"], dbfs, places=5)
                self.assertEqual(summary["audio"]["outside_tolerance_samples"], expected)

    def test_repeatability_still_fails_below_the_audio_threshold(self):
        code, summary = self.exercise(delta=2 ** -16, change_repeat=True)
        self.assertEqual(code, 1)
        self.assertEqual(summary["repeatability"], {"upstream": True, "port": False})

    def test_both_builds_cannot_drop_the_tail_or_change_rate(self):
        for change in ({"render_frames": 256}, {"render_rate": 44100}, {"missing_timing": True}):
            with self.subTest(change=change), self.assertRaises(ValueError):
                self.exercise(**change)

    def test_short_render_p95_stays_within_observed_callback_times(self):
        code, summary = self.exercise(frames=129, timings="11000\n17000\n")
        self.assertEqual(code, 0)
        for build in ("upstream", "port"):
            self.assertAlmostEqual(summary["median_by_build"][build]["callback_p95_us"], 16.7)

    def test_one_partial_callback_has_a_defined_percentile(self):
        code, summary = self.exercise(frames=49)
        self.assertEqual(code, 0)
        self.assertEqual(summary["median_by_build"]["port"]["callback_p95_us"], 13.0)

    def test_reference_uses_the_actual_input_even_without_wav_suffix(self):
        code, result = self.exercise(paced=4, float_input=True, input_name="recording")
        self.assertEqual(code, 0)
        self.assertTrue(result["audio_passed"])

    def test_paced_deadlines_are_counted_across_runs(self):
        for count in (1, 4):
            with self.subTest(count=count):
                code, summary = self.exercise(paced=count, float_input=True, misses=1)
                self.assertEqual(code, 1)
                self.assertTrue(summary["audio_passed"])
                self.assertFalse(summary["deadlines_passed"])
                self.assertEqual(summary["settings"]["instances"], count)
                self.assertTrue(summary["settings"]["paced"])
                self.assertEqual(summary["totals_by_build"]["upstream"],
                                 {"overruns": 0, "deadline_misses": 1})
                self.assertEqual(summary["totals_by_build"]["port"]["deadline_misses"], 0)

    def test_plugin_instance_count_is_exact_for_offline_and_paced_modes(self):
        with self.assertRaisesRegex(ValueError, "wrong VST3 instance count"):
            self.exercise(paced=4, float_input=True, report_instances=4)

    def test_partial_callback_timing_must_agree_with_logged_overruns(self):
        with self.assertRaisesRegex(ValueError, "overrun count disagrees"):
            self.exercise(paced=1, float_input=True,
                          timings="13000\n13000\n100000\n", overruns=0)

    def test_partial_callback_timing_accepts_the_renderer_overrun_count(self):
        code, summary = self.exercise(paced=1, float_input=True,
                                      timings="13000\n13000\n100000\n", overruns=1)
        self.assertEqual(code, 1)
        self.assertFalse(summary["deadlines_passed"])
        self.assertEqual(summary["totals_by_build"]["upstream"]["overruns"], 2)

    def test_solo_deadline_summary_cannot_override_two_misses_per_build(self):
        with self.assertRaisesRegex(ValueError, "inconsistent deadline measurements"):
            self.exercise(paced=4, float_input=True, solo_misses=2,
                          solo_status={"deadlines_passed": True})

    def test_overruns_fail_even_without_reported_scheduled_misses(self):
        code, summary = self.exercise(paced=1, float_input=True,
                                      timings="13000\n13000\n100000\n", overruns=1)
        self.assertEqual(code, 1)
        self.assertFalse(summary["deadlines_passed"])

    def test_paced_cpu_comparison_cannot_load_a_saved_gpu_request(self):
        with self.assertRaisesRegex(ValueError, "matching CPU conversion"):
            self.exercise(paced=4, float_input=True, gpu=True)

    def test_offline_comparison_refuses_mismatched_state_and_preset(self):
        with self.assertRaisesRegex(ValueError, "matching CPU conversion"):
            self.exercise(mismatch_port_preset=True)

    def test_stereo_branch_must_match_the_port_bundle_version(self):
        for version, legacy in (("0.0.4", True), ("0.0.5", False)):
            with self.subTest(version=version):
                code, _ = self.exercise(branch=True, version=version, legacy=legacy)
                self.assertEqual(code, 0)
                with self.assertRaisesRegex(ValueError, "matching CPU conversion"):
                    self.exercise(branch=True, version=version, legacy=not legacy)

    def test_bundle_identity_includes_resources_version_and_build(self):
        code, summary = self.exercise()
        self.assertEqual(code, 0)
        for key, version in (("upstream", "0.0.14"), ("port", "0.0.5")):
            bundle = summary["bundles"][key]
            self.assertEqual((bundle["version"], bundle["build"]), (version, "12"))
            self.assertRegex(bundle["sha256"], r"^[a-f0-9]{64}$")
        with self.assertRaisesRegex(ValueError, "changed during"):
            self.exercise(change_resource="during")

    def test_four_instances_require_the_identical_solo_bundles(self):
        with self.assertRaisesRegex(ValueError, "offline reference used different bundle identity"):
            self.exercise(paced=4, float_input=True, change_resource="between")
        with self.assertRaisesRegex(ValueError, "one-instance reference used different bundle identity"):
            self.exercise(paced=4, float_input=True, solo_status={"bundles": None})

    def test_paced_audio_must_match_offline_when_both_builds_change_identically(self):
        code, summary = self.exercise(paced=1, float_input=True, paced_change=0.01)
        self.assertEqual(code, 1)
        self.assertEqual(summary["audio_passed"], False)
        self.assertEqual(summary["matches_offline_reference"],
                         {"upstream": False, "port": False})

    def test_paced_comparison_rejects_mutated_offline_reference_identity(self):
        with self.assertRaisesRegex(ValueError, "offline reference did not pass audio"):
            self.exercise(paced=1, float_input=True, offline_status={"audio_passed": False})

    def test_paced_comparison_rejects_changed_and_incomplete_reference_audio(self):
        for mutation in ("wav", "missing", "extra", "summary", "all"):
            with self.subTest(mutation=mutation), self.assertRaisesRegex(ValueError, "offline reference"):
                self.exercise(paced=1, float_input=True, mutate_offline=mutation, paced_change=0.01)

    def test_solo_reference_requires_source_identity_and_offline_match(self):
        for change in ({"matches_offline_reference": None}, {"input_sha256": {}},
                       {"settings": {}}, {"output_sha256": {}}):
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "one-instance reference"):
                self.exercise(paced=4, float_input=True, solo_status=change)

    def test_both_builds_changing_audio_with_four_instances_fails(self):
        code, summary = self.exercise(paced=4, float_input=True, different_solo=True)
        self.assertEqual(code, 1)
        self.assertEqual(summary["audio"]["outside_tolerance_samples"], 0)
        self.assertFalse(summary["audio_passed"])
        self.assertEqual(summary["matches_single_instance"], {"upstream": False, "port": False})

    def test_paced_comparison_refuses_incomplete_and_unequal_work(self):
        for change in ({"report_instances": 1}, {"bad_slot": "audio"}, {"bad_slot": "latency"},
                       {"bad_slot": "missing"}, {"port_latency": 8}, {"dry": True}, {"priority": 20},
                       {"misses": 4}):
            with self.subTest(change=change), self.assertRaises(ValueError):
                self.exercise(paced=4, float_input=True, **change)

    def test_four_instance_comparison_refuses_failed_solo_reference(self):
        for status in ({"audio_passed": False}, {"deadlines_passed": False},
                       {"audio_passed": True, "deadlines_passed": False}):
            with self.subTest(status=status), self.assertRaisesRegex(
                    ValueError, "audio and deadline gates"):
                self.exercise(paced=4, float_input=True, solo_status=status)

    def test_paced_pitch_latency_may_match(self):
        code, summary = self.exercise(paced=4, float_input=True, latency=8)
        self.assertEqual(code, 0)
        self.assertTrue(summary["deadlines_passed"])
        self.assertEqual(summary["median_by_build"]["port"]["latency"], 8)


if __name__ == "__main__":
    unittest.main()
