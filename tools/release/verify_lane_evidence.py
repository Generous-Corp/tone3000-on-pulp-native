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
import math
import os
import stat
import sys
from array import array
from pathlib import Path

import derive_live_fixture
import live_a2_evidence as private

SCHEMA = "tone3000.standalone-lane-evidence.v1"
LANES = 4
# The recorder's own invariants (native/src/A2LaneAudio.hpp): the only rates and block sizes it records, one fixed
# window length per rate, and lane i plays fixture[n + offset_i] * gain_i.
CALLBACK_CAPACITY = {44100: 588, 48000: 512, 96000: 512}
BLOCK_SIZES = (32, 64, 128)
# The native loader reads at most 256 MiB (FixtureLoad.hpp) and a stereo frame is at least four bytes.
MAX_FIXTURE_FRAMES = (256 << 20) // 4
MAX_FIXTURE_BYTES = 256 << 20  # FixtureLoad.hpp refuses a file larger than this before reading it
# The A2 stage delay contract of verify_live_host_receipt.py (A2_ADDED_LATENCY): five lead quanta and one adapter
# quantum, rounded at the host rate. A test pins equality with that module.
A2_STAGE_DELAY = (5 + 1) * 128
A2_ADDED_LATENCY = {rate: (A2_STAGE_DELAY * rate + 24000) // 48000 for rate in (44100, 48000, 96000)}
PATHS = ((0, 1.0), (1, -0.75), (2, 0.5), (3, -0.25))


def _floats(pcm: bytes, label: str) -> array:
    """Little-endian float32 samples of one payload, every one finite."""
    values = array("f")
    values.frombytes(pcm)
    if sys.byteorder == "big":
        values.byteswap()
    if not all(map(math.isfinite, values)):
        raise EvidenceError(f"{label} holds a NaN or infinite sample")
    return values


class EvidenceError(ValueError):
    pass


# Native representation bounds: Mach readings are unsigned 64-bit, the timebase fractions unsigned 32-bit.
MACH_TICKS_MAX = (1 << 64) - 1
MACH_TIMEBASE_MAX = (1 << 32) - 1
# Evidence files are small (the manifest and rows well under 1 MiB, a payload under 1 MiB); this bounds every read.
MAX_EVIDENCE_BYTES = 64 << 20


def read_exact_bounded(fd: int, limit: int, role: str, minimum: int = 0) -> bytes:
    """Read the whole of an open file exactly as observed: refuse a size above `limit`, read at most size + 1 bytes
    and refuse any length other than the size, so a file that grew or shrank while it was read is not accepted.
    Failures name the role only, never a path or a value."""
    failure = ValueError(f"{role} is too large or changed while reading")
    size = os.fstat(fd).st_size  # the one observation of the size: every later decision uses this value
    if size < minimum:
        raise ValueError(f"{role} is smaller than its minimum size")
    if size > limit:
        raise failure
    chunks, remaining = [], size + 1
    while remaining > 0:
        chunk = os.read(fd, remaining)
        if not chunk:
            break
        chunks.append(chunk)
        remaining -= len(chunk)
    data = b"".join(chunks)
    if len(data) != size:
        raise failure
    return data


def _read(path: Path, role: str = "evidence file") -> bytes:
    """Every file is read exactly once; the bytes returned are the ones hashed, parsed and compared."""
    try:
        fd = os.open(path, os.O_RDONLY)
    except FileNotFoundError:
        raise EvidenceError(f"{role} is missing") from None
    except OSError:
        raise EvidenceError(f"{role} cannot be opened") from None
    try:
        return read_exact_bounded(fd, MAX_EVIDENCE_BYTES, role)
    except EvidenceError:
        raise
    except ValueError as error:
        raise EvidenceError(str(error)) from None
    except OSError:
        raise EvidenceError(f"{role} cannot be read") from None
    finally:
        os.close(fd)


def _read_fixture(path) -> bytes:
    """A fixture file as the native loader reads it (FixtureLoad.hpp loadFixtureFile): one observed size that is
    nonzero and within the cap, then a read of exactly that many bytes with nothing after them. A file that is
    larger than the cap, or grew or shrank while it was read, is refused before anything is hashed."""
    try:
        fd = os.open(path, os.O_RDONLY)
    except OSError:
        raise EvidenceError("the fixture is missing or cannot be opened") from None
    try:
        return read_exact_bounded(fd, MAX_FIXTURE_BYTES, "the fixture", minimum=1)
    except EvidenceError:
        raise
    except ValueError as error:
        raise EvidenceError(str(error)) from None
    except OSError:
        raise EvidenceError("the fixture cannot be read") from None
    finally:
        os.close(fd)


def _read_child(directory: Path, name: str, identities=None) -> bytes:
    path = directory / name
    role = "lane evidence" if name == "lane-evidence.json" else "evidence file"
    try:
        info = path.stat(follow_symlinks=False)
    except FileNotFoundError:
        raise EvidenceError(f"{role} is missing") from None
    except OSError:
        raise EvidenceError(f"{role} cannot be read") from None
    if path.resolve().parent != directory.resolve() or not stat.S_ISREG(info.st_mode):
        raise EvidenceError(f"{name} must be a regular, nonsymlink file inside the evidence directory")
    if identities is not None:
        identity = (info.st_dev, info.st_ino)
        if identity in identities:
            raise EvidenceError(f"{name} aliases another evidence artifact")
        identities.add(identity)
    return _read(path, role)


def _digest(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


UINT64_MAX = (1 << 64) - 1
UINT32_MAX = (1 << 32) - 1  # process and processor ids, sample rate, block size and per-callback frames are uint32


def _uint(value, label, *, minimum=0, maximum=UINT64_MAX):
    """A whole number within its native width (unsigned 64-bit unless a caller says narrower). The message names the
    label only: the supplied value is never echoed."""
    if type(value) is not int or value < minimum or value > maximum:
        raise EvidenceError(f"{label} must be a whole number within its native range")
    return value


def _wav_shape(wav: bytes, label: str):
    """The whole 44-byte header this tool chain writes, validated by the fixture tool's own validator."""
    try:
        return derive_live_fixture._float_wav_shape(wav)
    except derive_live_fixture.FixtureError as error:
        raise EvidenceError(f"{label} is not a valid WAV file") from error


def _unique_fields(pairs):
    fields = {}
    for key, value in pairs:
        if key in fields:
            raise ValueError("duplicate field")
        fields[key] = value
    return fields


def _reject_constant(_):
    raise ValueError("nonfinite constant")


def _evidence_json(data: bytes):
    try:
        return json.loads(private.json_text(data), object_pairs_hook=_unique_fields, parse_constant=_reject_constant)
    except (ValueError, RecursionError):
        raise EvidenceError("invalid lane evidence JSON") from None


def _consecutive(data: bytes, key, first, count, label, *, frames, rate=None, lane=None, heard=None, gpu_bounds=None, single_rig=None, complete=False, quanta=None):
    """One row per outer callback: first, first + 1, ... with no repeat, gap or extra, from this one buffer."""
    rows = [_evidence_json(line) for line in data.splitlines()]
    if len(rows) != count:
        raise EvidenceError(f"{label} rows are missing or extra")
    cycles = []
    generations = set()
    for offset, row in enumerate(rows):
        if not isinstance(row, dict) or _uint(row.get(key), f"{label} {key}") != first + offset:
            raise EvidenceError(f"{label} outer indices must run consecutively from the first, once each, in order")
        if lane is not None and _uint(row.get("lane"), f"{label} lane") != lane:
            raise EvidenceError(f"{label} row names another lane")
        if heard is not None and _uint(row.get("heard_lane_index"), f"{label} heard_lane_index") != heard:
            raise EvidenceError("a callback entry row names another heard lane")
        if _uint(row.get("frames"), f"{label} frames", minimum=1, maximum=UINT32_MAX) != frames:
            raise EvidenceError(f"{label} frames differ from the window block size")
        if rate is not None and _uint(row.get("sample_rate"), f"{label} sample_rate", minimum=1, maximum=UINT32_MAX) != rate:
            raise EvidenceError(f"{label} sample rate differs from the window")
        if single_rig is not None:
            generations.add(_uint(row.get("rig_generation"), f"{label} rig_generation", minimum=1))
        cycles.append(_uint(row.get("cycle_ns"), f"{label} cycle_ns", minimum=1))
        if heard is not None and _uint(row.get("observed_entry_steady_ns"),
                                       "observed_entry_steady_ns", minimum=1) != cycles[-1]:
            raise EvidenceError("callback cycle differs from its observed entry timestamp")
    if single_rig and len(generations) != 1:
        raise EvidenceError(f"{label} declares a single rig but callback generations differ")
    if gpu_bounds is not None:
        for row, edge, expected in ((rows[0], "before", gpu_bounds[0]), (rows[-1], "after", gpu_bounds[1])):
            delivery = row.get(edge)
            if not isinstance(delivery, dict) or \
                    _uint(delivery.get("gpu_blocks"), f"{label} {edge} gpu_blocks") != expected:
                raise EvidenceError(f"{label} GPU block bounds differ from the manifest")
    if complete and lane is not None:
        baseline = None
        previous_gpu = None
        phase_low, phase_high = 0, rate * 128
        initial_gpu = _uint(rows[0].get("before", {}).get("gpu_blocks") if isinstance(rows[0].get("before"), dict) else None,
                            f"{label} before gpu_blocks")
        for position, row in enumerate(rows):
            if row.get("realtime") is not True or row.get("discontinuity") is not False:
                raise EvidenceError(f"{label} complete capture is offline or discontinuous")
            for edge in ("before", "after"):
                delivery = row.get(edge)
                if not isinstance(delivery, dict):
                    raise EvidenceError(f"{label} {edge} delivery is missing")
                gpu = _uint(delivery.get("gpu_blocks"), f"{label} {edge} gpu_blocks")
                counters = tuple(_uint(delivery.get(key), f"{label} {edge} {key}")
                                 for key in ("fallback_blocks", "dropouts", "protected_cpu_blocks"))
                if baseline is None:
                    baseline = counters
                if counters != baseline or delivery.get("live") is not True or delivery.get("protected_audio") is not False:
                    raise EvidenceError(f"{label} complete capture declares a delivery failure")
                if previous_gpu is not None and ((edge == "before" and gpu != previous_gpu) or gpu < previous_gpu):
                    raise EvidenceError(f"{label} complete capture has discontinuous GPU delivery")
                previous_gpu = gpu
            # The producer's continuous-phase pacing rule (runtime produce_live_a2_capture.py validate_raw). The
            # SDK's callback-side selected-output counter (GpuNam.hpp audibleDelivery, Pulp
            # gpu_audio_transport.cpp) advances by the resampler's whole model quanta in each callback: every step
            # is floor or ceil of block * 48000 / (rate * 128), and one phase must explain every cumulative prefix.
            # The causal lead changes which input produced an output, not how many quanta a callback selects, so
            # there is no latency allowance or slack: "2 then 0" is refused.
            numerator, denominator = frames * 48000, rate * 128
            min_step, remainder = divmod(numerator, denominator)
            max_step = min_step + (remainder != 0)
            delivered = row["after"]["gpu_blocks"] - initial_gpu
            phase_low = max(phase_low, delivered * denominator - (position + 1) * numerator)
            phase_high = min(phase_high, (delivered + 1) * denominator - (position + 1) * numerator)
            step = row["after"]["gpu_blocks"] - row["before"]["gpu_blocks"]
            if not min_step <= step <= max_step or phase_low >= phase_high:
                raise EvidenceError(f"{label} GPU delivery violates per-callback pacing or one continuous resampler phase "
                                    f"at callback {position}")
        if rows[-1]["after"]["gpu_blocks"] - rows[0]["before"]["gpu_blocks"] != quanta:
            raise EvidenceError(f"{label} complete GPU delivery differs from the model quanta")
    return cycles, rows


def _complete_timing(manifest, entries, lanes):
    clock = manifest.get("clock", {})
    if not isinstance(clock, dict):
        raise EvidenceError("clock metadata must be an object")
    numer = _uint(clock.get("mach_timebase_numer", 0), "Mach timebase numerator", maximum=MACH_TIMEBASE_MAX)
    denom = _uint(clock.get("mach_timebase_denom", 0), "Mach timebase denominator", maximum=MACH_TIMEBASE_MAX)
    # A tick key that is present must be an unsigned integer whatever it holds; only an absent key, or an integer
    # zero, says the clock was not recorded. Truthiness would let false, 0.0, {}, [], null and "" pass as absent.
    ticks_present = bool(numer or denom)
    for entry in entries:
        for key in ("observed_entry_mach_ticks", "outer_exit_mach_ticks"):
            if key in entry and _uint(entry[key], key):
                ticks_present = True
    for lane in lanes:
        for row in lane:
            for key in ("start_mach_ticks", "end_mach_ticks"):
                if key in row and _uint(row[key], key):
                    ticks_present = True
    if ticks_present and (not numer or not denom):
        raise EvidenceError("Mach readings require a positive timebase")
    previous_exit = 0
    previous_cycle = 0
    previous_tick_exit = 0
    previous_tick_entry = 0
    for index, entry in enumerate(entries):
        cycle = entry["cycle_ns"]
        outer_exit = _uint(entry.get("outer_exit_steady_ns"), "outer exit", minimum=1)
        if cycle <= previous_cycle or cycle < previous_exit or outer_exit < cycle:
            raise EvidenceError("complete outer intervals must increase without overlap")
        previous_end = cycle
        for lane in lanes:
            row = lane[index]
            start = _uint(row.get("start_ns"), "lane start", minimum=1)
            end = _uint(row.get("end_ns"), "lane end", minimum=1)
            if start < previous_end or end <= start or end > outer_exit:
                raise EvidenceError("complete lane intervals must be ordered inside their outer callback")
            if _uint(row.get("since_cycle_entry_ns"), "time since cycle entry") != start - cycle:
                raise EvidenceError("derived lane delay differs from its clock readings")
            previous_end = end
        if ticks_present:
            tick_entry = _uint(entry.get("observed_entry_mach_ticks"), "Mach entry", minimum=1)
            tick_exit = _uint(entry.get("outer_exit_mach_ticks"), "Mach exit", minimum=1)
            if tick_entry <= previous_tick_entry or tick_entry < previous_tick_exit or tick_exit < tick_entry:
                raise EvidenceError("complete Mach outer intervals must increase without overlap")
            # Every converted reading is a native uint64 of nanoseconds; the producer refuses one that overflows.
            if tick_entry * numer // denom > UINT64_MAX or tick_exit * numer // denom > UINT64_MAX:
                raise EvidenceError("a converted Mach outer reading exceeds unsigned 64-bit nanoseconds")
            previous_tick_end = tick_entry
            for lane in lanes:
                row = lane[index]
                start = _uint(row.get("start_mach_ticks"), "Mach lane start", minimum=1)
                end = _uint(row.get("end_mach_ticks"), "Mach lane end", minimum=1)
                if start < previous_tick_end or end <= start or end > tick_exit:
                    raise EvidenceError("complete Mach lane intervals must be ordered inside the outer callback")
                for field, ticks in (("start_mach_ns", start), ("end_mach_ns", end)):
                    if _uint(row.get(field), field) != ticks * numer // denom:
                        raise EvidenceError("derived Mach nanoseconds differ from the timebase conversion")
                previous_tick_end = end
            previous_tick_entry, previous_tick_exit = tick_entry, tick_exit
        else:
            for lane in lanes:
                for field in ("start_mach_ns", "end_mach_ns"):
                    if _uint(lane[index].get(field), field) != 0:
                        raise EvidenceError("Mach nanoseconds must be zero when no Mach clock was recorded")
        previous_cycle, previous_exit = cycle, outer_exit


def _fixture_samples(data: bytes):
    """(rate, interleaved float32 samples) of a fixture: a derived float32 file, or the pinned 16-bit original."""
    try:
        rate, _, frames = derive_live_fixture._float_wav_shape(data)
        return rate, _floats(data[44:44 + frames * 8], "the fixture")
    except derive_live_fixture.FixtureError:
        pass
    try:
        rate, _, planes = derive_live_fixture.read_wav(data)
    except derive_live_fixture.FixtureError as error:
        raise EvidenceError("the fixture cannot be read") from error
    return rate, array("f", [planes[channel][n] for n in range(len(planes[0])) for channel in (0, 1)])


def check_manifest(directory: Path, expected_heard_lane=None, fixture_path=None):
    directory = Path(directory)
    manifest = _evidence_json(_read_child(directory, "lane-evidence.json"))
    if not isinstance(manifest, dict) or manifest.get("schema") != SCHEMA:
        raise EvidenceError("not a lane-evidence manifest")
    if type(manifest.get("complete")) is not bool:
        raise EvidenceError("complete must be a boolean")
    for flag in ("recorder_valid", "windows_aligned"):
        if type(manifest.get(flag)) is not bool:
            raise EvidenceError(f"{flag} must be a boolean")
    reasons = manifest.get("incomplete_reasons")
    if not isinstance(reasons, list) or any(type(reason) is not str for reason in reasons):
        raise EvidenceError("incomplete_reasons must be a list of strings")
    if manifest["complete"] and (not manifest["recorder_valid"] or not manifest["windows_aligned"] or reasons):
        raise EvidenceError("complete contradicts the recorder, window alignment or incomplete reasons")
    heard = _uint(manifest.get("heard_lane_index"), "heard_lane_index")
    launch = _uint(manifest.get("launch_heard_lane_index"), "launch_heard_lane_index")
    mask = _uint(manifest.get("observed_heard_lane_mask"), "observed_heard_lane_mask")
    rate = _uint(manifest.get("sample_rate"), "sample_rate", minimum=1, maximum=UINT32_MAX)
    count = _uint(manifest.get("callback_count"), "callback_count", minimum=1)
    block_size = _uint(manifest.get("block_size"), "block_size", minimum=1, maximum=UINT32_MAX)
    expected_frames = count * block_size
    if _uint(manifest.get("frames"), "frames", minimum=1) != expected_frames:
        raise EvidenceError("manifest frames differ from the window frame count")
    first_outer = _uint(manifest.get("first_outer_index"), "first_outer_index")
    if first_outer != 0:
        raise EvidenceError("outer indices are zero-based: first_outer_index must be 0")
    if _uint(manifest.get("last_outer_index"), "last_outer_index") != first_outer + count - 1:
        raise EvidenceError("first and last outer index do not span exactly the callback count")
    if heard >= LANES:
        raise EvidenceError("heard_lane_index is not one of the four lanes")
    if launch != heard or mask != 1 << heard:
        raise EvidenceError("the lane copied to the device is not the lane chosen at launch")
    if expected_heard_lane is not None:
        if type(expected_heard_lane) is not int or heard != expected_heard_lane:
            raise EvidenceError("heard_lane_index is not the requested lane")
    if manifest.get("heard_lane_fixed") is not True:
        raise EvidenceError("the heard lane must be fixed for the window")
    lanes = manifest.get("lanes")
    if not isinstance(lanes, list) or len(lanes) != LANES:
        raise EvidenceError("the manifest must hold four lanes")
    window_id = manifest.get("window_id")
    if type(window_id) is not str or not window_id:
        raise EvidenceError("window_id must be a nonempty string")
    process_id = _uint(manifest.get("process_id"), "process_id", minimum=1, maximum=UINT32_MAX)
    first_cycle = _uint(manifest.get("first_cycle_ns"), "first_cycle_ns", minimum=1)
    last_cycle = _uint(manifest.get("last_cycle_ns"), "last_cycle_ns", minimum=1)
    if window_id != f"w-{process_id}-{rate}-{first_cycle}-{last_cycle}":
        raise EvidenceError("window_id must encode the process, rate and cycle bounds")
    if manifest["complete"]:
        # A complete capture is exactly the recorder's fixed window, of a fixture long enough to feed every lane.
        if rate not in CALLBACK_CAPACITY or block_size not in BLOCK_SIZES:
            raise EvidenceError("the recorder only records 44100, 48000 or 96000 Hz in 32, 64 or 128 frame callbacks")
        if count != CALLBACK_CAPACITY[rate]:
            raise EvidenceError(f"a complete capture at {rate} Hz has {CALLBACK_CAPACITY[rate]} callbacks, and this one does not")
        fixture_digest = manifest.get("fixture_sha256")
        if type(fixture_digest) is not str or len(fixture_digest) != 64 or \
                any(c not in "0123456789abcdef" for c in fixture_digest):
            raise EvidenceError("fixture_sha256 must be a 64-digit lowercase hex digest")
        fixture_frames = _uint(manifest.get("fixture_frames"), "fixture_frames", minimum=1)
        if fixture_frames < expected_frames + PATHS[-1][0]:
            raise EvidenceError("the fixture is too short to have supplied the recorded frames and the path offsets")
        if fixture_frames > MAX_FIXTURE_FRAMES:
            raise EvidenceError("the fixture is longer than the 256 MiB the native loader reads")
    ids = set()
    pinned_pcm = {}
    inputs = {}
    identities = set()
    lane_cycles = []
    lane_records = []
    quanta = None
    if manifest["complete"]:
        numerator = count * block_size * 48000
        denominator = rate * 128
        if numerator % denominator:
            raise EvidenceError("complete capture must contain whole model quanta")
        quanta = numerator // denominator
    targets = set()
    for index, lane in enumerate(lanes):
        if not isinstance(lane, dict) or _uint(lane.get("index"), "lane index") != index:
            raise EvidenceError("lanes must be listed in order")
        if type(lane.get("single_rig")) is not bool:
            raise EvidenceError(f"lane {index} single_rig must be a boolean")
        if manifest["complete"] and not lane["single_rig"]:
            raise EvidenceError(f"complete capture declares a rig change in lane {index}")
        if _uint(lane.get("frames"), f"lane {index} frames", minimum=1) != expected_frames or \
                _uint(lane.get("channels"), f"lane {index} channels", minimum=1) != 2:
            raise EvidenceError(f"lane {index} shape differs from the window")
        if _uint(lane.get("window_callbacks"), f"lane {index} window_callbacks", minimum=1) != count:
            raise EvidenceError(f"lane {index} window_callbacks differs from the callback row count")
        target = _uint(lane.get("window_target"), f"lane {index} window_target", minimum=1)
        targets.add(target)
        if target < count:
            raise EvidenceError(f"lane {index} window_target is smaller than its callback count")
        gpu_bounds = (_uint(lane.get("initial_gpu_blocks"), f"lane {index} initial_gpu_blocks", minimum=1),
                      _uint(lane.get("final_gpu_blocks"), f"lane {index} final_gpu_blocks", maximum=(1 << 63) - 1))
        ids.add(_uint(lane.get("processor_id"), f"lane {index} processor_id", minimum=1, maximum=UINT32_MAX))
        if manifest["complete"]:
            latency = lane.get("added_latency_samples")
            if type(latency) is not int or latency != A2_ADDED_LATENCY[rate]:
                raise EvidenceError(f"lane {index} added_latency_samples must be the integer {A2_ADDED_LATENCY[rate]} "
                                    f"the A2 delay contract gives at {rate} Hz")
            offset, gain = PATHS[index]
            if _uint(lane.get("path_offset_frames"), f"lane {index} path_offset_frames") != offset or \
                    type(lane.get("path_gain")) not in (int, float) or lane["path_gain"] != gain:
                raise EvidenceError(f"lane {index} does not use the recorder's path (offset {offset}, gain {gain})")
        if _uint(lane.get("process_id"), f"lane {index} process_id", minimum=1, maximum=UINT32_MAX) != process_id:
            raise EvidenceError(f"lane {index} belongs to another process")
        if type(lane.get("window_id")) is not str or not lane["window_id"] or lane["window_id"] != window_id:
            raise EvidenceError(f"lane {index} names another window")
        if _uint(lane.get("first_outer_index"), f"lane {index} first_outer_index") != first_outer or \
                _uint(lane.get("last_outer_index"), f"lane {index} last_outer_index") != manifest["last_outer_index"]:
            raise EvidenceError(f"lane {index} outer bounds differ from the window's")
        # Canonical, lane-specific names: a file of another lane cannot stand in, even with its digest repinned.
        for key, name in ((f"{d}_{kind}_file", f"lane-{index}-{d}.{kind}") for d in ("input", "output")
                          for kind in ("wav", "f32le")):
            if lane.get(key) != name:
                raise EvidenceError(f"lane {index} {key} must be {name}")
        if lane.get("callbacks_file") != f"lane-{index}-callbacks.jsonl":
            raise EvidenceError(f"lane {index} callbacks_file must be lane-{index}-callbacks.jsonl")
        for direction in ("input", "output"):
            wav = _read_child(directory, lane[f"{direction}_wav_file"], identities)
            pcm = _read_child(directory, lane[f"{direction}_f32le_file"], identities)
            if _digest(wav) != lane[f"{direction}_wav_sha256"]:
                raise EvidenceError(f"lane {index} {direction} WAV does not match its digest")
            if _digest(pcm) != lane[f"{direction}_f32le_sha256"]:
                raise EvidenceError(f"lane {index} {direction} payload does not match its digest")
            wav_rate, channels, frames = _wav_shape(wav, f"lane {index} {direction} WAV")
            if wav_rate != rate or wav[44:] != pcm:
                raise EvidenceError(f"lane {index} {direction} payload is not the WAV's data chunk at the window's rate")
            declared = _uint(lane.get(f"{direction}_f32le_frames"), f"lane {index} {direction} frames", minimum=1)
            if _uint(lane.get(f"{direction}_f32le_channels"), "channels") != channels or declared != frames \
                    or len(pcm) != 8 * declared:
                raise EvidenceError(f"lane {index} {direction} payload shape is wrong")
            if frames != expected_frames:
                raise EvidenceError(f"lane {index} {direction} does not match the window frame count")
            samples = _floats(pcm, f"lane {index} {direction} payload")
            if direction == "input":
                inputs[index] = samples
            if direction == "output":
                pinned_pcm[index] = pcm
        callbacks = _read_child(directory, lane["callbacks_file"], identities)
        if _digest(callbacks) != lane["callbacks_sha256"]:
            raise EvidenceError(f"lane {index} callbacks file does not match its digest")
        cycles, records = _consecutive(callbacks, "outer_index", first_outer, count,
                                       f"lane {index} callbacks", frames=block_size, rate=rate, lane=index, gpu_bounds=gpu_bounds,
                                       single_rig=lane["single_rig"], complete=manifest["complete"], quanta=quanta)
        lane_cycles.append(cycles)
        lane_records.append(records)
    if manifest["complete"]:
        # Lane j plays fixture[n + offset_j] * gain_j. Lane 0 is the fixture itself at unity gain, so every other
        # lane's input is fixed by lane 0's, frame for frame, in float32, wherever lane 0 has the frames. A lane's
        # files cannot be another lane's, and an input that carries no signal is not a capture of the fixture.
        for index in range(LANES):
            if not any(inputs[index]):
                raise EvidenceError(f"lane {index} input is silent")
        for index in range(1, LANES):
            offset, gain = PATHS[index]
            usable = (expected_frames - offset) * 2
            expected = array("f", [value * gain for value in inputs[0][offset * 2:offset * 2 + usable]])
            if inputs[index][:usable] != expected:
                raise EvidenceError(f"lane {index} input is not fixture[n + {offset}] * {gain} of lane 0's fixture")
        if fixture_path is not None:
            data = _read_fixture(fixture_path)
            if _digest(data) != manifest["fixture_sha256"]:
                raise EvidenceError("the fixture file is not the one the manifest names")
            fixture_rate, fixture = _fixture_samples(data)
            if fixture_rate != rate or len(fixture) // 2 != manifest["fixture_frames"]:
                raise EvidenceError("the fixture's rate or length differs from the manifest")
            # Every lane over its whole window, against the complete transformed fixture.
            for index in range(LANES):
                offset, gain = PATHS[index]
                expected = array("f", [value * gain for value in fixture[offset * 2:(offset + expected_frames) * 2]])
                if inputs[index] != expected:
                    raise EvidenceError(f"lane {index} input is not the fixture file at offset {offset} and gain {gain}")
    if len(targets) != 1:
        raise EvidenceError("lane window targets differ")
    if manifest["complete"] and next(iter(targets)) != count:
        raise EvidenceError("a complete capture must reach the shared window target")
    if len(ids) != LANES:
        raise EvidenceError("processor ids must be distinct")
    # The lane whose output is pinned as the window's rendered output is the heard lane, and the files agree.
    pinned = lanes[heard]
    if manifest.get("heard_output_f32le_file") != f"lane-{heard}-output.f32le" or \
            manifest.get("heard_output_f32le_file") != pinned["output_f32le_file"] or \
            manifest.get("heard_output_f32le_sha256") != pinned["output_f32le_sha256"] or \
            _digest(pinned_pcm[heard]) != manifest["heard_output_f32le_sha256"]:
        raise EvidenceError("the pinned rendered output is not the heard lane's output")
    if manifest.get("callback_entry_file") != "callback-entry.jsonl":
        raise EvidenceError("callback_entry_file must be callback-entry.jsonl")
    entry = _read_child(directory, "callback-entry.jsonl", identities)
    if _digest(entry) != manifest["callback_entry_sha256"]:
        raise EvidenceError("the callback entry file does not match its digest")
    entry_cycles, entry_records = _consecutive(entry, "index", first_outer, count, "callback entry", frames=block_size, heard=heard)
    if first_cycle != entry_cycles[0] or last_cycle != entry_cycles[-1]:
        raise EvidenceError("manifest cycle bounds differ from callback entries")
    for index, cycles in enumerate(lane_cycles):
        if cycles != entry_cycles:
            raise EvidenceError(f"lane {index} callback cycles differ from callback entries")
    if manifest["complete"]:
        _complete_timing(manifest, entry_records, lane_records)
    return manifest


def main(argv=None):
    args = list(sys.argv[1:] if argv is None else argv)
    if not 1 <= len(args) <= 2:
        print("inconsistent: usage is verify_lane_evidence.py <evidence directory> [heard lane]", file=sys.stderr)
        return 2
    expected = None
    if len(args) == 2:
        if args[1] not in ("0", "1", "2", "3"):  # checked as text, so no digit count can reach int()
            print("inconsistent: the requested heard lane must be 0, 1, 2 or 3", file=sys.stderr)
            return 2
        expected = int(args[1])
    try:
        check_manifest(Path(args[0]), expected)
    except EvidenceError as error:
        print(f"inconsistent: {error}", file=sys.stderr)
        return 2
    except (OSError, KeyError, TypeError, ValueError, RecursionError):
        # Never echo a path or a value: these carry them. The role of the failure is all a caller needs.
        print("inconsistent: an input could not be read or is malformed", file=sys.stderr)
        return 2
    print("consistent (raw file agreement only)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
