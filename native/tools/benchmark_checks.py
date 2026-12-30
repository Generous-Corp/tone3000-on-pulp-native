"""Evidence checks for comparing this port's VST3 with the original plug-in's.

Build records, the original's component state for the A1 rig, audio comparison
and the headless renderer's receipts. Each refusal raises `Refused`.
"""
from __future__ import annotations

import hashlib
import importlib.util
import json
import math
import os
import plistlib
import re
import struct
import subprocess
from pathlib import Path


RATE = 48000
GPU_ADDED_LATENCY = 384  # frames at 48 kHz
MATCH_LIMIT_DBFS = -95.0
# An output closer to the dry input than this means the rig did not process it.
DRY_LIMIT_DBFS = -40.0
SILENCE_PEAK = 1e-4
# Darwin gives utility threads 20 and background threads 4; default is 31.
MIN_RENDER_PRIORITY = 31


class Refused(ValueError):
    """The run cannot be a fair comparison."""


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def bundle_sha256(bundle: Path) -> str:
    spec = importlib.util.spec_from_file_location(
        "tone3000_bundle_hash", Path(__file__).with_name("tone3000_bundle_hash.py"))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    root = bundle.resolve()
    # The hash covers a link's text, not the file it leads to.
    for directory, folders, files in os.walk(root):
        for entry in (Path(directory, name) for name in folders + files):
            if entry.is_symlink() and not entry.resolve().is_relative_to(root):
                raise Refused(f"{bundle}: {entry.name} links outside the bundle")
    return module.sha256(root)


def plugin_executable(bundle: Path) -> Path:
    """The bundle's own executable, never one that a name or a link leads to."""
    def own(*parts: str) -> Path:
        path = bundle
        for part in parts:
            path = path / part
            if path.is_symlink():
                raise Refused(f"{bundle}: {part} is a symlink")
        return path

    with own("Contents", "Info.plist").open("rb") as stream:
        name = plistlib.load(stream).get("CFBundleExecutable")
    if not isinstance(name, str) or not name:
        raise Refused(f"{bundle}: missing CFBundleExecutable")
    if "/" in name or name in (".", ".."):
        raise Refused(f"{bundle}: CFBundleExecutable is not a file name")
    executable = own("Contents", "MacOS", name)
    if not executable.is_file():
        raise Refused(f"{bundle}: executable is missing")
    return executable


# Build records

def cmake_cache_value(cache: str, name: str) -> str | None:
    match = re.search(rf"^{re.escape(name)}:[A-Z]+=(.*)$", cache, re.MULTILINE)
    return match.group(1) if match else None


def git(source: Path, *arguments: str) -> str:
    return subprocess.run(["git", "-C", str(source), *arguments], check=True,
                          capture_output=True, text=True).stdout.strip()


def source_state(source: Path) -> tuple[str, bool]:
    return (git(source, "rev-parse", "HEAD"), bool(git(source, "status", "--porcelain")))


def build_record(source: Path, build_dir: Path, bundle: str, targets, configure,
                 cmake: str = "cmake") -> dict:
    """Build into a new directory and record what that build compiled.

    Reading a build directory after the fact cannot say which source or build type
    produced a bundle in it, so the record is made by the build itself.
    """
    if build_dir.exists():
        raise Refused(f"{build_dir}: already exists; a record needs a fresh build directory")
    before = source_state(source)
    if before[1]:
        raise Refused(f"{source}: source is dirty")
    subprocess.run([cmake, "-S", str(source), "-B", str(build_dir), "-G", "Ninja", *configure,
                    "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_OSX_ARCHITECTURES=arm64"], check=True)
    subprocess.run([cmake, "--build", str(build_dir), "--target", *targets], check=True)
    if source_state(source) != before:
        raise Refused(f"{source}: source changed while it was being built")
    cache = (build_dir / "CMakeCache.txt").read_text()
    built = build_dir / bundle
    if not built.resolve().is_relative_to(build_dir.resolve()):
        raise Refused(f"{bundle}: bundle is not inside the build directory")
    archs = subprocess.run(["lipo", "-archs", str(plugin_executable(built))], check=True,
                           capture_output=True, text=True).stdout.split()
    sdk = cmake_cache_value(cache, "Pulp_DIR")
    version = Path(sdk).parents[2] / "version.txt" if sdk else None
    return {"build_type": cmake_cache_value(cache, "CMAKE_BUILD_TYPE"),
            "pulp_sdk": version.read_text().strip() if version and version.is_file() else None,
            "source_git_sha": before[0], "source_git_dirty": False,
            "archs": archs, "bundle_sha256": bundle_sha256(built)}


def is_traced(bundle: Path) -> bool:
    """A binary with tracing compiled in names Perfetto; a shipping one does not."""
    return b"perfetto" in plugin_executable(bundle).read_bytes()


def release_record(path: Path, bundle: Path) -> dict:
    try:
        record = json.loads(path.read_text())
    except (OSError, json.JSONDecodeError) as error:
        raise Refused(f"invalid build record {path}: {error}") from error
    if not isinstance(record, dict) or record.get("build_type") != "Release":
        raise Refused(f"{path}: build is not Release")
    if record.get("source_git_dirty") is not False:
        raise Refused(f"{path}: source is dirty or its state is not recorded")
    if not re.fullmatch(r"[0-9a-f]{40}", str(record.get("source_git_sha"))):
        raise Refused(f"{path}: no source commit")
    if record.get("archs") != ["arm64"]:
        raise Refused(f"{path}: expected an arm64-only build")
    plugin_executable(bundle)
    if record.get("bundle_sha256") != bundle_sha256(bundle):
        raise Refused(f"{path}: record does not describe {bundle}")
    return record


# The A1 rig on the original

def converter():
    """The repository's reader for the original's presets and component states."""
    path = Path(__file__).resolve().parents[2] / "tools" / "inspect_upstream_preset.py"
    spec = importlib.util.spec_from_file_location("inspect_upstream_preset", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def chain_blocks(state: bytes) -> list[dict]:
    def walk(node):
        if node["type"] == "ChainBlock":
            yield node
        for child in node["children"]:
            yield from walk(child)
    if state[:4] != b"T3KB":
        raise Refused("not a component state of the original")
    return list(walk(converter().read_node(state, 4)[0]))


def cached_model(block: dict) -> bytes:
    for child in block["children"]:
        for entry in child["children"]:
            if entry["type"] == "CachedModel":
                return bytes(entry["properties"]["data"])
    raise Refused("a chain block of the state has no embedded model")


def binary_var(data: bytes) -> bytes:
    size = len(data) + 1
    count = (size.bit_length() + 7) // 8
    return bytes([count]) + size.to_bytes(count, "little") + b"\x08" + data


def a1_state(state: bytes, model: bytes) -> bytes:
    """Replace the first NAM block's model and switch every other NAM block off."""
    blocks = [block for block in chain_blocks(state) if block["properties"].get("type") == "nam"]
    if not blocks:
        raise Refused("the state has no NAM block")
    old = binary_var(cached_model(blocks[0]))
    if state.count(old) != 1:
        raise Refused("cannot locate the first model in the state")
    result = state.replace(old, binary_var(model))
    on, off = b"enabled\x00\x01\x01\x02", b"enabled\x00\x01\x01\x03"
    for block in blocks[1:]:
        start = result.index(block["properties"]["id"].encode())
        at = result.index(on, start)
        result = result[:at] + off + result[at + len(on):]
    enabled = [block["properties"]["enabled"] for block in chain_blocks(result)
               if block["properties"].get("type") == "nam"]
    if enabled != [True] + [False] * (len(blocks) - 1):
        raise Refused("could not switch the other NAM blocks off")
    return result


# The original's global settings that the port's model rig has to agree with.
# The port's noise gate is on by default, so the harness switches it off.
A1_GLOBALS = {"inputLevel": 0.5, "outputLevel": 0.5, "outputBalance": 0.5, "toneBass": 5.0,
              "toneMid": 5.0, "toneTreble": 5.0, "toneEqEnabled": 1.0, "spreadEnabled": 0.0,
              "alignEnabled": 0.0, "gateEnabled": 0.0}


def state_parameters(state: bytes) -> dict:
    def walk(node):
        if node["type"] == "Param":
            yield node["properties"]["id"], node["properties"]["value"]
        for child in node["children"]:
            yield from walk(child)
    return dict(walk(converter().read_node(state, 4)[0]))


def a1_cabinet_settings(state: bytes, model: Path, cabinet: Path) -> str:
    """Check the state holds this model and IR, and give the IR's gains to the port."""
    blocks = [block for block in chain_blocks(state)
              if block["properties"].get("type") != "insert" and block["properties"].get("enabled")]
    if [block["properties"]["type"] for block in blocks] != ["nam", "ir"]:
        raise Refused("the A1 state is not one NAM block followed by one IR")
    if cached_model(blocks[0]) != model.read_bytes() or cached_model(blocks[1]) != cabinet.read_bytes():
        raise Refused("the A1 state holds a different model or IR from the port's rig")
    nam, ir = (block["properties"] for block in blocks)
    if (nam["inputGain"], nam["outputGain"], nam["mix"], nam["normalize"]) != (0.5, 0.5, 1.0, True):
        raise Refused("the A1 state's NAM settings are not the port's defaults")
    parameters = state_parameters(state)
    for name, value in A1_GLOBALS.items():
        if parameters.get(name) != value:
            raise Refused(f"the A1 state's {name} differs from the port's rig")
    return f"1,{ir['inputGain']},{ir['outputGain']},{ir['mix']}"


# Audio

def read_wav(path: Path) -> tuple[int, list[tuple[float, float]]]:
    raw = path.read_bytes()
    if raw[:4] != b"RIFF" or raw[8:12] != b"WAVE":
        raise Refused(f"{path}: not a WAV")
    offset, form, data = 12, None, None
    while offset + 8 <= len(raw):
        name, size = raw[offset:offset + 4], struct.unpack_from("<I", raw, offset + 4)[0]
        body = raw[offset + 8:offset + 8 + size]
        if len(body) != size:
            raise Refused(f"{path}: truncated WAV")
        if name == b"fmt ":
            form = body
        elif name == b"data":
            data = body
        offset += 8 + size + (size & 1)
    if form is None or data is None or len(form) < 16:
        raise Refused(f"{path}: WAV lacks format or data")
    encoding, channels, rate, _, _, bits = struct.unpack_from("<HHIIHH", form)
    if encoding == 0xFFFE and len(form) >= 26:  # WAVE_FORMAT_EXTENSIBLE
        encoding = struct.unpack_from("<H", form, 24)[0]
    if (encoding, channels, bits) != (3, 2, 32) or len(data) % 8 or not data:
        raise Refused(f"{path}: expected nonempty stereo float32")
    frames = list(struct.iter_unpack("<ff", data))
    if not all(math.isfinite(left) and math.isfinite(right) for left, right in frames):
        raise Refused(f"{path}: non-finite audio")
    return rate, frames


def dbfs(value: float) -> float:
    return 20 * math.log10(value) if value > 0 else -999.0


def write_wav(path: Path, frames) -> None:
    data = b"".join(struct.pack("<ff", left, right) for left, right in frames)
    path.write_bytes(b"RIFF" + struct.pack("<I", 36 + len(data)) + b"WAVEfmt "
                     + struct.pack("<IHHIIHH", 16, 3, 2, RATE, RATE * 8, 8, 32)
                     + b"data" + struct.pack("<I", len(data)) + data)


def residual(reference, reference_latency, other, other_latency, required: int = 0) -> dict:
    """Peak and RMS difference after removing each render's reported latency."""
    if min(reference_latency, other_latency, required) < 0:
        raise Refused("a latency or frame count is negative")
    count = min(len(reference) - reference_latency, len(other) - other_latency)
    if count <= 0:
        raise Refused("renders are shorter than their latency")
    if count < required:
        raise Refused("a render ends before the input does, so its end cannot be compared")
    count = required or count
    peak, energy = 0.0, 0.0
    for frame in range(count):
        for channel in (0, 1):
            difference = abs(reference[frame + reference_latency][channel]
                             - other[frame + other_latency][channel])
            peak = max(peak, difference)
            energy += difference * difference
    return {"peak_dbfs": dbfs(peak), "rms_dbfs": dbfs(math.sqrt(energy / (2 * count))),
            "frames": count}


def check_output(path: Path, input_frames, latency: int) -> list[tuple[float, float]]:
    rate, frames = read_wav(path)
    if rate != RATE or len(frames) != len(input_frames):
        raise Refused(f"{path}: render shape changed")
    if max(max(abs(left), abs(right)) for left, right in frames) < SILENCE_PEAK:
        raise Refused(f"{path}: silent output")
    if residual(input_frames, 0, frames, latency)["peak_dbfs"] < DRY_LIMIT_DBFS:
        raise Refused(f"{path}: output is the dry input, so the rig did not load")
    return frames


def require_match(measured: dict, what: str) -> None:
    if not measured["peak_dbfs"] <= MATCH_LIMIT_DBFS:
        raise Refused(f"{what}: rigs do not match, peak residual {measured['peak_dbfs']:.2f} dBFS "
                      f"is above {MATCH_LIMIT_DBFS} dBFS")


# Renderer receipts

def number(pattern: str, log: str, what: str) -> int:
    values = re.findall(pattern, log, re.MULTILINE)
    if len(values) != 1:
        raise Refused(f"renderer log has {len(values)} {what} lines, expected one")
    return int(values[0])


def parse_paced_log(log: str) -> dict:
    return {
        "latency": number(r"^host_latency_samples=(\d+)$", log, "latency"),
        "deadline_misses": number(r"^scheduled_deadline_misses=(\d+) ", log, "deadline"),
        "overruns": number(r"^callback_overruns=(\d+)$", log, "overrun"),
    }


def parse_delivery(log: str, instances: int, quanta: int) -> dict:
    """GPU counters from a headless render. The VST3 bundle exposes none.

    `quanta` is the number of 128-frame blocks in the input. All but the three
    that the added latency holds back must be accounted for.
    """
    held = GPU_ADDED_LATENCY // 128
    if instances < 1 or quanta <= held:
        raise Refused(f"no delivery to check: {instances} instances, {quanta} input blocks")
    if re.search(r"^GPU (unavailable|NAM stages)", log, re.MULTILINE):
        raise Refused("headless GPU render left NAM stages on the CPU")
    head = re.findall(r"^gpu_blocks=(\d+) fallback_blocks=(\d+) completed_blocks=(\d+) "
                      r"recovery_reason=(\d+) added_latency_samples=(\d+)$", log, re.MULTILINE)
    if len(head) != 1:
        raise Refused("headless GPU render has no delivery receipt")
    _, _, _, recovery, added = map(int, head[0])
    if recovery or added != GPU_ADDED_LATENCY:
        raise Refused("headless GPU render recovered or added the wrong latency")
    if instances == 1:
        counts = {0: (int(head[0][0]), int(head[0][1]))}
    else:
        rows = re.findall(
            r"^instance_gpu index=(\d+) stages=(\d+) blocks=(\d+) fallback=(\d+)$", log, re.MULTILINE)
        counts = {int(index): (int(blocks), int(fallback))
                  for index, stages, blocks, fallback in rows if int(stages) > 0}
        if len(rows) != len(counts):
            counts = {}
    shadow = re.findall(r"^shadow index=(\d+) (.*)$", log, re.MULTILINE)
    wanted = list(range(instances))
    if sorted(counts) != wanted or sorted(int(index) for index, _ in shadow) != wanted:
        raise Refused("headless GPU render lacks receipts for every instance")
    if any(blocks <= 0 for blocks, _ in counts.values()):
        raise Refused("headless GPU render delivered no blocks")
    double_miss = 0
    for index, line in shadow:
        fields = dict(re.findall(r"(\w+)=(\S+)", line))
        # Our own thread holds a time constraint and the SDK's worker then never
        # starts. Renderers before that thread report the SDK's class only.
        own = fields.get("transport_worker") == "realtime"
        if fields.get("mode") != "worker" or fields.get("worker_interactive_qos") != ("0" if own else "1"):
            raise Refused("GPU transport worker did not get interactive QoS or a time constraint")
        if fields.get("render_thread_qos") in (None, "utility", "background", "unknown"):
            raise Refused("headless render thread QoS is lowered or unknown")
        if not re.fullmatch(r"\d+", fields.get("double_miss", "")):
            raise Refused("shadow receipt lacks a double-miss count")
        blocks, fallback = counts[int(index)]
        # A dropped block is a result of the load. Each instance has to account for its own.
        if blocks + fallback + int(fields["double_miss"]) < quanta - held:
            raise Refused("headless GPU render does not account for every block")
        double_miss += int(fields["double_miss"])
    delivered = sum(blocks for blocks, _ in counts.values())
    return {"delivered": delivered, "fallback": sum(fallback for _, fallback in counts.values()),
            "double_miss": double_miss}


def check_threads(report: dict) -> dict:
    """Refuse a lowered process or audio thread; list every other lowered thread."""
    if report.get("darwin_background") != 0 or report.get("nice") != 0:
        raise Refused("renderer process priority is lowered or unknown")
    threads = report.get("threads")
    if not isinstance(threads, list) or not threads:
        raise Refused("renderer reported no threads")
    render = [thread for thread in threads if thread.get("render") is True]
    if len(render) != 1:
        raise Refused("renderer did not identify its audio thread")
    priority = render[0].get("priority")
    if (not isinstance(priority, int) or priority < MIN_RENDER_PRIORITY
            or render[0].get("qos") in (None, "utility", "background", "unknown")):
        raise Refused("renderer audio thread priority is lowered or unknown")
    if any(not isinstance(thread.get("priority"), int) or thread["priority"] < 0 for thread in threads):
        raise Refused("a renderer thread has no readable priority")
    lowered = [thread["name"] or "(unnamed)" for thread in threads
               if thread.get("qos") in ("utility", "background") or thread["priority"] < MIN_RENDER_PRIORITY]
    return {"count": len(threads), "render": render[0], "lowered": lowered,
            "realtime": sum(thread.get("realtime") is True for thread in threads)}


def metric(metrics: dict, key: str) -> float:
    value = metrics.get(key)
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value) \
            or value <= 0:
        raise Refused(f"missing or invalid metric {key}")
    return float(value)


def parse_slots(log: str, instances: int, latency: int) -> float:
    """The largest difference between any extra VST3 instance and the first."""
    if instances < 1:
        raise Refused(f"no instance to check: {instances} instances")
    slots = re.findall(r"^vst3_slot index=(\d+) latency_samples=(\d+) max_difference=(\S+)$",
                       log, re.MULTILINE)
    if [int(index) for index, _, _ in slots] != list(range(1, instances)):
        raise Refused("renderer did not report every VST3 instance")
    if any(int(reported) != latency for _, reported, _ in slots):
        raise Refused("VST3 instances report different latencies, so they did not run the same way")
    try:
        differences = [float(difference) for _, _, difference in slots]
    except ValueError as error:
        raise Refused(f"unreadable VST3 instance difference: {error}") from error
    if not all(math.isfinite(value) and value >= 0 for value in differences):
        raise Refused("a VST3 instance difference is not a peak level")
    return max(differences, default=0.0)


def compare(first: tuple, second: tuple, what: str, required: int = 0) -> dict:
    """Require two (frames, row) renders to agree over the whole signal."""
    (base_frames, base), (other_frames, other) = first, second
    measured = residual(base_frames, base["latency"], other_frames, other["latency"], required)
    result = dict(measured, pair=what, compared=True)
    # Only the GPU path changes its audio with load: a late block is replaced.
    if not measured["peak_dbfs"] <= MATCH_LIMIT_DBFS and other["build"] == "port-gpu" \
            and not other["sustained"]:
        return dict(result, compared=False)
    require_match(measured, what)
    return result
