"""Reproduce owner-only checkout permissions without changing the checkout."""
import os
from pathlib import Path
import stat
import subprocess
import tempfile
import unittest

from stage_v004 import DISTRIBUTION_RESOURCES

PROJECT = Path(__file__).resolve().parents[2]
CMAKE = PROJECT / "native/cmake"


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
                if source == "upstream-source.json":
                    original.write_bytes((PROJECT / source).read_bytes())
                original.chmod(0o600)

            build = root / "build"
            (native / "CMakeLists.txt").write_text(f"""cmake_minimum_required(VERSION 3.24)
project(NoticeCopies NONE)
set(T3K_NAM_SOURCE_ROOT "${{CMAKE_CURRENT_SOURCE_DIR}}/../plugin")
include("{CMAKE.as_posix()}/UpstreamReceipt.cmake")
include("{CMAKE.as_posix()}/DistributionResources.cmake")
file(WRITE "${{CMAKE_CURRENT_BINARY_DIR}}/receipts.txt" "${{_receipts}}")
file(WRITE "${{CMAKE_CURRENT_BINARY_DIR}}/notices.txt" "${{_notices}}")
""")
            destination = build / "Tone3000Distribution"
            for attempt in range(2):
                if attempt:
                    (native / "LICENSE").write_bytes(b"updated notice")
                    (destination / "upstream-source.json").chmod(0o600)
                subprocess.run(["cmake", "-S", native, "-B", build, "-G", "Ninja"],
                               check=True, umask=0o077)
                # Fail for duplicate upstream receipt rules even if configure succeeded.
                subprocess.run(["ninja", "-C", build, "-t", "targets"], check=True,
                               stdout=subprocess.DEVNULL)
                for filename, folder_name in (("receipts.txt", "."), ("notices.txt", "ModelNotices")):
                    outputs = (build / filename).read_text().split(";")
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
