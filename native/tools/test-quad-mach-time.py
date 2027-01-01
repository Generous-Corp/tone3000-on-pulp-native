#!/usr/bin/env python3
"""Compile the production Mach conversion for Windows and test its Apple arithmetic."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile


def main():
    header = Path(__file__).resolve().parents[1] / "src/QuadProcessor.hpp"
    source = header.read_text()
    matches = re.findall(r"  static std::uint64_t machNs\([^\n]+\n.*?^  }", source, re.M | re.S)
    assert len(matches) == 1, "production Mach conversion must be uniquely identified"
    conversion = matches[0]
    stub = "namespace std { using uint64_t = unsigned long long; }\n"
    stub += "struct CaptureResult { unsigned machNumer, machDenom; };\n"
    compiler = shutil.which("clang++")
    assert compiler, "clang++ is required for the Windows-target compile regression"
    # Own every artifact under the caller's working directory.
    with tempfile.TemporaryDirectory(prefix="mach-time-test-", dir=Path.cwd()) as folder:
        root = Path(folder)
        unit = root / "conversion.cpp"
        unit.write_text(stub + conversion)
        subprocess.run([compiler, "--target=i686-pc-windows-msvc", "-std=c++20", "-pedantic-errors",
                        "-fsyntax-only", str(unit)], check=True)
        unit.write_text(stub + conversion + """
int main() {
#ifdef __APPLE__
  if (machNs(12, {3, 2}) != 18) return 1;
  if (machNs(1ULL << 63, {2, 2}) != (1ULL << 63)) return 2;
#else
  if (machNs(12, {3, 2}) != 0) return 3;
#endif
  if (machNs(12, {0, 2}) || machNs(12, {3, 0})) return 4;
}
""")
        for platform in ("-D__APPLE__", "-U__APPLE__"):
            binary = root / "conversion"
            subprocess.run([compiler, "-std=c++20", platform, str(unit), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True)
    print("PASS: Windows-target compilation and Apple/non-Apple conversion behavior")


if __name__ == "__main__":
    main()
