import tempfile
import unittest
from pathlib import Path

import check_quad_marker
import live_host_preflight

MARKER = live_host_preflight.QUAD_LANES_MARKER


class QuadMarkerCheck(unittest.TestCase):
    def run_on(self, data):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "standalone"
            binary.write_bytes(data)
            return check_quad_marker.main([str(binary)])

    def test_exactly_one_nul_delimited_literal_passes(self):
        self.assertEqual(self.run_on(b"\0prefix\0" + MARKER + b"\0tail\0"), 0)

    def test_a_marker_without_its_leading_nul_fails(self):
        # The release source once kept a single copy that began right after other bytes, with no leading NUL.
        self.assertEqual(self.run_on(b"abc" + MARKER + b"\0"), 1)

    def test_a_second_copy_or_an_absent_marker_fails(self):
        self.assertEqual(self.run_on(b"\0" + MARKER + b"\0" + b"\0" + MARKER + b"\0"), 1)
        self.assertEqual(self.run_on(b"\0no marker here\0"), 1)

    def test_missing_module_has_no_private_diagnostic(self):
        from contextlib import redirect_stderr
        from io import StringIO
        from unittest import mock
        with tempfile.TemporaryDirectory() as directory, redirect_stderr(StringIO()) as err:
            self.assertEqual(check_quad_marker.main([str(Path(directory) / "private-canary")]), 2)
            self.assertEqual(err.getvalue().strip(), "Standalone executable is too large or changed while reading")

        with mock.patch.object(check_quad_marker.private, "read_input", side_effect=OSError("private-canary")), \
                redirect_stderr(StringIO()) as err:
            self.assertEqual(check_quad_marker.main(["private-canary"]), 2)
            self.assertNotIn("private-canary", err.getvalue())

    def test_oversized_module_is_refused_before_reading(self):
        from unittest import mock
        payload = b"\0" + MARKER + b"\0"
        with mock.patch.object(check_quad_marker, "EXECUTABLE_LIMIT", len(payload) - 1), \
                mock.patch("os.fdopen", side_effect=AssertionError("unexpected read")):
            self.assertEqual(self.run_on(payload), 2)
        with mock.patch.object(check_quad_marker, "EXECUTABLE_LIMIT", len(payload)):
            self.assertEqual(self.run_on(payload), 0)

    def test_usage_is_refused(self):
        self.assertEqual(check_quad_marker.main([]), 2)


if __name__ == "__main__":
    unittest.main()
