"""Check one directory of separate Avid DTT ValidatorRunAllTests captures."""
import argparse
import json
import re
import stat
import sys
from pathlib import Path

REQUIRED = {"describe_validation", "load_unload", "parameters"}
OPTIONAL = {"data_model", "parameter_traversal.random.fast"}
EFFECT = "com.generouscorp.tone3000.preview"
PASS = "E_COMPLETED_PASS"


def unique_object(pairs):
    result = dict(pairs)
    if len(result) != len(pairs):
        raise ValueError("duplicate JSON key")
    return result


def fourcc(code):
    return str(int.from_bytes(code, "big"))


def read_capture(path):
    if not stat.S_ISREG(path.lstat().st_mode):
        raise ValueError("expected a regular capture file")
    return path.read_text(encoding="utf-8")


def check_json(path, name):
    data = json.loads(read_capture(path), object_pairs_hook=unique_object)
    if not isinstance(data, dict):
        raise ValueError("expected JSON object")
    if data.get("result_status") != PASS:
        raise ValueError(f"expected {PASS}, got {data.get('result_status')}")
    if "effectgui" in json.dumps(data).lower():
        raise ValueError("unexpected EffectGUI diagnostic")
    count = "2" if name == "parameters" else "1"
    if data.get("summary") != {"total": count, "successful": count}:
        raise ValueError("incomplete result summary")

    result = data.get("result")
    rows = result if name == "parameters" else [result]
    if not isinstance(rows, list) or len(rows) != int(count):
        raise ValueError("wrong number of results")
    plugins = {fourcc(b"T3K1"), fourcc(b"T3KN")}
    for row in rows:
        if not isinstance(row, dict):
            raise ValueError("invalid result")
        for record in (data, row):
            if record.get("test_id", f"test.{name}") != f"test.{name}" or (
                record.get("effect_id", EFFECT) != EFFECT
            ):
                raise ValueError("wrong test or effect")
        if name == "parameters" or name in OPTIONAL:
            if row.get("effect_id") != EFFECT:
                raise ValueError("wrong or missing effect")
        expected = "Test stage completed and PASSED"
        if name == "data_model":
            # The extra s is in the vendor's data_model result text.
            expected = f"Successsfully created data models for: {EFFECT}"
        if row.get("logs") != expected:
            raise ValueError("unexpected result log")
        if name == "parameters":
            triad = row.get("triad_id")
            if not isinstance(triad, dict):
                raise ValueError("missing triad")
            plugin = triad.get("plugin_id")
            if (triad.get("manufacture_id") != fourcc(b"Gnrs")
                    or triad.get("product_id") != fourcc(b"T3KP")
                    or not isinstance(plugin, str) or plugin not in plugins):
                raise ValueError("wrong or duplicate TONE3000 triad")
            plugins.remove(plugin)
            params = row.get("parameter")
            if not isinstance(params, list) or not params or not all(
                isinstance(p, dict) and isinstance(p.get("parameter_name"), str)
                and p["parameter_name"].strip() for p in params
            ):
                raise ValueError("missing parameters")


def check_text(path, name, bundle, saved):
    test = f"test.{name}"
    entry = f"test_id: {test}, path: {bundle}/"
    lines = []
    for line in read_capture(path).splitlines():
        line = line.strip()
        if "effectgui" in line.lower():
            raise ValueError("unexpected EffectGUI diagnostic")
        if line and not re.fullmatch(
            r"\[pulp:info\]  AAX host: value update #[0-9]+ "
            r"(?:p[A-Fa-f0-9]{8}|MasterBypassID)=-?[0-9]+\.[0-9]+ source=[0-9]+", line
        ):
            lines.append(line)
    # Compare the entire DTT record so a second run or contradictory summary fails.
    expected = [
        "Initializing DSH", "Script to Execute: ValidatorRunAllTests",
        "Plug-ins to test:", f"{bundle}/", "Tests to run:", test,
        "Running tests", entry, f"result_status: {PASS}",
        f"Saved result file to: {saved}", "Tearing down DSH...", "done",
        "Test results:", f"1 tests returned {PASS}:", entry, "!!!!!",
        "PASSED: ValidatorRunAllTests - All tests passed, were canceled, or did not provide results",
        "1 passed, 0 failed, 0 warnings, 0 cancelled, 0 failed to complete.",
    ]
    if lines and re.fullmatch(
        r"Total suite time: (?:[0-9]+ days?, )?(?:[0-9]+ hours?, )?"
        r"(?:[0-9]+ minutes?, )?[0-9]+ seconds?\.", lines[-1]
    ):
        lines.pop()
    if lines != expected:
        raise ValueError("expected one matching completed DTT text record")


def verify(root, bundle):
    if not root.is_dir() or not bundle.is_absolute() or bundle.suffix != ".aaxplugin":
        raise ValueError("expected a receipt directory and absolute .aaxplugin path")
    captures = {p.stem: p for p in root.glob("*.txt")}
    names = REQUIRED | captures.keys() | {p.name for p in root.iterdir() if p.is_dir()}
    if root.is_symlink() or any(p.is_symlink() for p in root.iterdir()):
        raise ValueError("linked captures are not supported")
    for name in sorted(names):
        try:
            if name not in REQUIRED | OPTIONAL or name not in captures:
                raise ValueError("unknown test or missing capture")
            result_dir = root / name / "run_all_tests_result"
            if not result_dir.is_dir() or result_dir.is_symlink():
                raise ValueError("expected an original result directory")
            files = list(result_dir.iterdir())
            if len(files) != 1 or not re.fullmatch(
                rf"test\.{re.escape(name)}__[^/]+\.json", files[0].name
            ):
                raise ValueError("expected one matching JSON file")
            check_json(files[0], name)
            check_text(captures[name], name, bundle, files[0].absolute())
        except ValueError as error:
            raise ValueError(f"{name}: {error}") from error
    return sorted(names)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--bundle", type=Path, required=True)
    args = parser.parse_args()
    try:
        names = verify(args.directory, args.bundle)
    except (ValueError, OSError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        return 1
    print("PASS:", ", ".join(names))
    return 0


if __name__ == "__main__":
    sys.exit(main())
