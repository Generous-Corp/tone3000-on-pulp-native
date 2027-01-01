#!/usr/bin/env python3
"""Check that a lane-evidence.json manifest agrees with the files it names.

Raw consistency only: nothing here says a capture is good or approved. It re-hashes every file, checks each bare
f32le payload is byte-for-byte the data chunk of its WAV, and checks that the heard lane, the one copied to the
device, is the same lane in the manifest, in the pinned output payload and in every callback-entry row. A producer
that knows which lane it asked for passes it as expected_heard_lane, which is the only defence against a manifest
and its entry file both being repinned consistently to another lane.
"""
import hashlib
import json
import sys
from pathlib import Path

SCHEMA = "tone3000.standalone-lane-evidence.v1"
LANES = 4


class EvidenceError(ValueError):
    pass


def _sha(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def _uint(value, label, *, minimum=0):
    if type(value) is not int or value < minimum:
        raise EvidenceError(f"{label} must be a whole number, not {value!r}")
    return value


def check_manifest(directory: Path, expected_heard_lane=None):
    directory = Path(directory)
    manifest = json.loads((directory / "lane-evidence.json").read_text())
    if not isinstance(manifest, dict) or manifest.get("schema") != SCHEMA:
        raise EvidenceError("not a lane-evidence manifest")
    heard = _uint(manifest.get("heard_lane_index"), "heard_lane_index")
    launch = _uint(manifest.get("launch_heard_lane_index"), "launch_heard_lane_index")
    if launch != heard or manifest.get("observed_heard_lane_mask") != 1 << heard:
        raise EvidenceError("the lane copied to the device is not the lane chosen at launch")
    if heard >= LANES:
        raise EvidenceError("heard_lane_index is not one of the four lanes")
    if expected_heard_lane is not None and heard != expected_heard_lane:
        raise EvidenceError(f"heard_lane_index is {heard}, not the requested {expected_heard_lane}")
    if manifest.get("heard_lane_fixed") is not True:
        raise EvidenceError("the heard lane must be fixed for the window")
    lanes = manifest.get("lanes")
    if not isinstance(lanes, list) or len(lanes) != LANES:
        raise EvidenceError("the manifest must hold four lanes")
    ids = set()
    for index, lane in enumerate(lanes):
        if not isinstance(lane, dict) or lane.get("index") != index or type(lane.get("index")) is not int:
            raise EvidenceError("lanes must be listed in order")
        ids.add(_uint(lane.get("processor_id"), f"lane {index} processor_id", minimum=1))
        if lane.get("window_id") != manifest.get("window_id"):
            raise EvidenceError(f"lane {index} names another window")
        for direction in ("input", "output"):
            wav_path = directory / lane[f"{direction}_wav_file"]
            pcm_path = directory / lane[f"{direction}_f32le_file"]
            wav, pcm = wav_path.read_bytes(), pcm_path.read_bytes()
            if hashlib.sha256(wav).hexdigest() != lane[f"{direction}_wav_sha256"]:
                raise EvidenceError(f"lane {index} {direction} WAV does not match its digest")
            if hashlib.sha256(pcm).hexdigest() != lane[f"{direction}_f32le_sha256"]:
                raise EvidenceError(f"lane {index} {direction} payload does not match its digest")
            if len(wav) < 44 or wav[44:] != pcm:
                raise EvidenceError(f"lane {index} {direction} payload is not the WAV's data chunk")
            if lane[f"{direction}_f32le_channels"] != 2 or len(pcm) != 8 * lane[f"{direction}_f32le_frames"]:
                raise EvidenceError(f"lane {index} {direction} payload shape is wrong")
        if _sha(directory / lane["callbacks_file"]) != lane["callbacks_sha256"]:
            raise EvidenceError(f"lane {index} callbacks file does not match its digest")
    if len(ids) != LANES:
        raise EvidenceError("processor ids must be distinct")
    # The lane whose output is pinned as the window's rendered output is the heard lane, and the files agree.
    pinned = lanes[heard]
    if manifest.get("heard_output_f32le_file") != pinned["output_f32le_file"] or \
            manifest.get("heard_output_f32le_sha256") != pinned["output_f32le_sha256"]:
        raise EvidenceError("the pinned rendered output is not the heard lane's output")
    if _sha(directory / pinned["output_f32le_file"]) != manifest["heard_output_f32le_sha256"]:
        raise EvidenceError("the heard lane's payload does not match the pinned digest")
    entry = directory / manifest["callback_entry_file"]
    if _sha(entry) != manifest["callback_entry_sha256"]:
        raise EvidenceError("the callback entry file does not match its digest")
    rows = [json.loads(line) for line in entry.read_text().splitlines() if line]
    if len(rows) != manifest["callback_count"] or any(row.get("heard_lane_index") != heard for row in rows):
        raise EvidenceError("a callback entry row names another heard lane, or rows are missing")
    return manifest


def main(argv=None):
    args = list(sys.argv[1:] if argv is None else argv)
    expected = int(args[1]) if len(args) > 1 else None
    try:
        check_manifest(Path(args[0]), expected)
    except (EvidenceError, OSError, KeyError, ValueError, TypeError) as error:
        print(f"inconsistent: {error}", file=sys.stderr)
        return 2
    print("consistent (raw file agreement only)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
