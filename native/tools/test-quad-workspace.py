#!/usr/bin/env python3
"""Run the quad suite without allowing it to delete the caller's evidence."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    args = parser.parse_args()
    executable = args.executable.resolve(strict=True)
    verifier = Path(__file__).resolve().parents[2] / "tools/release/verify_lane_evidence.py"
    names = ("quad-evidence-test", "quad-rows-test", "quad-heard2-evidence", "quad-heard-bad",
             "quad-heard2-real", "quad-worker-test", "quad-input-isolation-test", "quad-loader-test", "quad-mono-input-test")
    # This wrapper owns only its unique directory under the caller-selected CWD.
    with tempfile.TemporaryDirectory(prefix="quad-workspace-test-", dir=Path.cwd()) as temporary:
        root = Path(temporary)
        for name in names:
            directory = root / name
            directory.mkdir()
            (directory / "caller-owned.txt").write_text("must survive\n")
        subprocess.run([str(executable)], cwd=root, check=True)
        for name in names:
            if (root / name / "caller-owned.txt").read_text() != "must survive\n":
                raise RuntimeError(f"the quad suite modified caller-owned evidence: {name}")
        owned = list(root.glob("quad-test-run-*"))
        if len(owned) != 1 or not owned[0].is_dir():
            raise RuntimeError("the quad suite must create one private evidence directory")
        subprocess.run([sys.executable, "-B", str(verifier), str(owned[0] / "quad-heard2-evidence"), "2"],
                       check=True)
    print("PASS: all caller-owned evidence survives; native producer evidence is consistent")


if __name__ == "__main__":
    main()
