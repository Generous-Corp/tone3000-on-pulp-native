#!/usr/bin/env python3
"""Compare offscreen Vellum captures against the pinned upstream scenario suite."""

import argparse
import json
from pathlib import Path

from PIL import Image, ImageChops


def compare(reference_path, candidate_path):
    missing = [label for label, path in
               (("reference", reference_path), ("candidate", candidate_path))
               if not path.is_file()]
    if missing:
        return {"missing": missing}

    with Image.open(reference_path) as reference, Image.open(candidate_path) as candidate:
        if reference.size != candidate.size:
            return {"reference_size": reference.size, "candidate_size": candidate.size}
        difference = ImageChops.difference(reference.convert("RGBA"), candidate.convert("RGBA"))
        channels = difference.split()
        maximum = channels[0]
        for channel in channels[1:]:
            maximum = ImageChops.lighter(maximum, channel)
        histogram = maximum.histogram()
        return {
            "pixels": reference.width * reference.height,
            "changed_pixels": sum(histogram[1:]),
            "max_channel_delta": next(i for i in range(255, -1, -1) if histogram[i]),
        }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("fixtures", type=Path, help="Pinned upstream scenarios.json")
    parser.add_argument("reference", type=Path)
    parser.add_argument("candidate", type=Path)
    parser.add_argument("--scenario", action="append",
                        help="Limit the run to a named scenario. Default is the entire suite.")
    args = parser.parse_args()
    scenario_ids = [scene["id"] for scene in json.loads(args.fixtures.read_text())["scenarios"]]
    if not scenario_ids or len(set(scenario_ids)) != len(scenario_ids):
        parser.error("fixture scenario IDs must be unique and nonempty")
    selected = set(args.scenario or scenario_ids)
    if unknown := selected.difference(scenario_ids):
        parser.error(f"unknown scenarios: {', '.join(sorted(unknown))}")

    results = {}
    for scenario_id in scenario_ids:
        if scenario_id not in selected:
            continue
        filename = f"{scenario_id}.png"
        try:
            results[scenario_id] = compare(args.reference / filename, args.candidate / filename)
        except OSError as error:
            results[scenario_id] = {"error": str(error)}
    compared = sum("changed_pixels" in result for result in results.values())
    identical = sum(result.get("changed_pixels") == 0 for result in results.values())
    print(json.dumps({
        "requested": len(results),
        "compared": compared,
        "identical": identical,
        "different": compared - identical,
        "missing_reference": sum("reference" in result.get("missing", ()) for result in results.values()),
        "missing_candidate": sum("candidate" in result.get("missing", ()) for result in results.values()),
        "size_mismatch": sum("reference_size" in result for result in results.values()),
        "read_error": sum("error" in result for result in results.values()),
        "scenarios": results,
    }, indent=2))
    return int(identical != len(results))


if __name__ == "__main__":
    raise SystemExit(main())
