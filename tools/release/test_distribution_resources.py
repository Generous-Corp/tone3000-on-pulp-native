"""Reproduce owner-only checkout permissions without changing the checkout."""
import os
from pathlib import Path
import stat
import subprocess
import tempfile
import unittest

from stage_v004 import DISTRIBUTION_RESOURCES

HELPER = Path(__file__).resolve().parents[2] / "native/cmake/DistributionResources.cmake"


@unittest.skipUnless(os.name == "posix", "requires POSIX file permissions")
class DistributionResourcesTest(unittest.TestCase):
    def test_private_checkout_creates_readable_receipts_and_notices(self):
        with tempfile.TemporaryDirectory(prefix="private source ") as folder:
            root = Path(folder)
            native = root / "native"
            for index, source in enumerate(DISTRIBUTION_RESOURCES.values()):
                original = root / source
                original.parent.mkdir(parents=True, exist_ok=True)
                original.write_bytes(f"license {index}\r\n".encode())
                original.chmod(0o600)

            run = root / "copy.cmake"
            run.write_text(f"""cmake_minimum_required(VERSION 3.24)
set(T3K_NAM_SOURCE_ROOT "${{CMAKE_CURRENT_SOURCE_DIR}}/../plugin")
set(T3K_UPSTREAM_RECEIPT "${{CMAKE_CURRENT_SOURCE_DIR}}/../upstream-source.json")
include("{HELPER.as_posix()}")
file(WRITE receipts.txt "${{_receipts}}")
file(WRITE notices.txt "${{_notices}}")
""")
            destination = native / "Tone3000Distribution"
            for attempt in range(2):
                if attempt:
                    (native / "LICENSE").write_bytes(b"updated notice")
                subprocess.run(["cmake", "-P", run], cwd=native, check=True, umask=0o077)
                for filename, folder_name in (("receipts.txt", "."), ("notices.txt", "ModelNotices")):
                    outputs = (native / filename).read_text().split(";")
                    expected = [destination / name for name in DISTRIBUTION_RESOURCES
                                if Path(name).parent == Path(folder_name)]
                    self.assertCountEqual([Path(s).resolve() for s in outputs],
                                          [p.resolve() for p in expected])
                for name, source in DISTRIBUTION_RESOURCES.items():
                    with self.subTest(name=name, attempt=attempt):
                        original, copy = root / source, destination / name
                        self.assertEqual(copy.read_bytes(), original.read_bytes())
                        self.assertEqual(stat.S_IMODE(copy.stat().st_mode), 0o644)
                        self.assertEqual(stat.S_IMODE(original.stat().st_mode), 0o600)
                        self.assertFalse(copy.samefile(original))


if __name__ == "__main__":
    unittest.main()
