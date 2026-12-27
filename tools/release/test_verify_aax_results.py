"""Synthetic DTT receipts only."""
import json
import tempfile
import unittest
from pathlib import Path

import verify_aax_results as gate


class Results(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.bundle = self.root / "Native Preview.aaxplugin"
        stage = {"logs": "Test stage completed and PASSED"}
        for name in ("load_unload", "describe_validation"):
            self.capture(name, stage)
        self.rows = [
            dict(stage, effect_id="com.generouscorp.tone3000.preview",
                 triad_id={"manufacture_id": "1198420595", "product_id": "1412647760",
                           "plugin_id": plugin}, parameter=[{"parameter_name": "Gain"}])
            for plugin in ("1412647758", "1412647729")
        ]
        self.result = self.capture("parameters", self.rows)
        self.log = self.root / "parameters.txt"

    def capture(self, name, result):
        saved = self.root / name / "run_all_tests_result" / f"test.{name}__42.json"
        saved.parent.mkdir(parents=True, exist_ok=True)
        count = "2" if isinstance(result, list) else "1"
        saved.write_text(json.dumps(dict(result_status="E_COMPLETED_PASS", result=result,
                                         summary=dict(total=count, successful=count))))
        (self.root / f"{name}.txt").write_text(f"""Initializing DSH
Script to Execute: ValidatorRunAllTests
Plug-ins to test:
  {self.bundle}/
Tests to run:
  test.{name}
Running tests
  test_id: test.{name}, path: {self.bundle}/
    result_status: E_COMPLETED_PASS
    Saved result file to: {saved}
Tearing down DSH...
done
Test results:
  1 tests returned E_COMPLETED_PASS:
    test_id: test.{name}, path: {self.bundle}/
!!!!!
PASSED: ValidatorRunAllTests - All tests passed, were canceled, or did not provide results
1 passed, 0 failed, 0 warnings, 0 cancelled, 0 failed to complete.
""")
        return saved

    def verify(self):
        return gate.verify(self.root, self.bundle)

    def test_required_only_then_missing(self):
        self.assertEqual(len(self.verify()), 3)
        self.log.unlink()
        self.assertRaises(ValueError, self.verify)

    def test_optional_abort_despite_banner(self):
        saved = self.capture("data_model", {})
        saved.write_text('{"result_status":"E_ABORTED"}')
        with self.assertRaisesRegex(ValueError, "data_model.*E_ABORTED"):
            self.verify()

    def test_bad_text_with_good_json(self):
        original = self.log.read_text()
        for old, new in [
            ("E_COMPLETED_PASS", "E_ABORTED"), ("1 tests returned", "0 tests returned"),
            ("0 cancelled", "1 cancelled"), ("test.parameters", "test.parameters_extra"),
            ("Native Preview", "Other"), ("Running tests", "Running tests\nMissing custom EffectGUI"),
            ("__42.json", "__43.json"), ("done", "done\nresult_status: E_COMPLETED_PASS"),
        ]:
            with self.subTest(new=new):
                self.log.write_text(original.replace(old, new, 1))
                self.assertRaises(ValueError, self.verify)

    def test_bad_json_with_good_text(self):
        original = self.result.read_text()
        for old, new in [
            ("E_COMPLETED_PASS", "E_CANCELLED"), ('"2"', '"0"'),
            ("tone3000.preview", "other"), ("1412647758", "1412647729"),
            ("1412647760", "0"), ("1198420595", "0"),
            ("{", '{"result_status":"E_ABORTED",'), ('"result"', '"missing"'),
        ]:
            with self.subTest(old=old):
                self.result.write_text(original.replace(old, new, 1))
                self.assertRaises(ValueError, self.verify)

    def test_parameters_and_summary_are_complete(self):
        original = self.result.read_text()
        for old, new in (('"Gain"', '42'), ('"Gain"', '"  "'), ('"Gain"', 'NaN')):
            with self.subTest(new=new):
                self.result.write_text(original.replace(old, new, 1))
                self.assertRaises(ValueError, self.verify)

    def test_dtt_status_cannot_hide_inside_an_ignored_line(self):
        original = self.log.read_text()
        update = "[pulp:info]  AAX host: value update #1 p5194A1DA=0.5000 source=0"
        for line in (update + " E_ABORTED", "Total suite time: E_ABORTED"):
            with self.subTest(line=line):
                self.log.write_text(original + line + "\n")
                self.assertRaises(ValueError, self.verify)
        for elapsed in ("1 second.", "1 minute, 3 seconds.", "1 hour, 0 minutes, 5 seconds."):
            with self.subTest(elapsed=elapsed):
                self.log.write_text(original + update + f"\nTotal suite time: {elapsed}\n")
                self.verify()

    def test_optional_incomplete_capture_is_rejected(self):
        (self.root / "data_model").mkdir()
        self.assertRaises(ValueError, self.verify)

    def test_result_link_is_not_a_capture(self):
        external = self.root / "saved.json"
        self.result.rename(external)
        self.result.symlink_to(external)
        self.assertRaises(ValueError, self.verify)

    def test_collision(self):
        self.result.with_name("test.parameters__43.json").write_text(self.result.read_text())
        self.assertRaises(ValueError, self.verify)


if __name__ == "__main__":
    unittest.main()
