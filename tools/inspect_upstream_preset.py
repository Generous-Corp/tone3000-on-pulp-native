#!/usr/bin/env python3
"""Validate upstream T3KH/T3KB preset framing without framework dependencies."""
from __future__ import annotations

import argparse
import hashlib
import json
import math
import struct
from pathlib import Path

MAX_FILE_BYTES = 128 * 1024 * 1024
MAX_ASSET_BYTES = 64 * 1024 * 1024
CONTROLS = {
    "inputLevel": (0.0, 1.0, 0.5),
    "outputLevel": (0.0, 1.0, 0.5),
    "gateThreshold": (-100.0, 0.0, -80.0),
    "gateEnabled": (0.0, 1.0, 1.0),
    "gateRelease": (5.0, 500.0, 50.0),
    "gateHold": (0.0, 200.0, 20.0),
    "gateRange": (20.0, 80.0, 80.0),
    "targetLoudness": (-60.0, 0.0, -18.0),
}
TONE_CONTROLS = {
    "toneBass": (0.0, 10.0, 5.0),
    "toneMid": (0.0, 10.0, 5.0),
    "toneTreble": (0.0, 10.0, 5.0),
    "toneEqEnabled": (0.0, 1.0, 1.0),
}
PRESET_CONTROLS = CONTROLS | TONE_CONTROLS
DEFAULT_EQ_BANDS = (
    ("lowshelf", 100.0, 0.71),
    ("bell", 250.0, 1.0),
    ("bell", 650.0, 1.0),
    ("bell", 1600.0, 1.0),
    ("bell", 3500.0, 1.4),
    ("highshelf", 8000.0, 0.71),
)
# The serial route has no stereo image stage. Accept its unchanged upstream
# defaults while retaining diagnostics for edited settings.
DEFAULT_IMAGE_CONTROLS = {
    "outputBalance": 0.5,
    "spreadEnabled": 0.0,
    "spreadOffset": 0.8125,
    "spreadWobble": 0.25,
    "spreadWobbleEnabled": 1.0,
    "spreadCrossover": 0.5,
    "spreadCrossoverEnabled": 1.0,
    "spreadDiffuseEnabled": 1.0,
    "alignEnabled": 0.0,
    "alignOffset": 0.5,
    "alignWobble": 0.25,
    "alignWobbleEnabled": 0.0,
    "alignCrossover": 0.5,
    "alignCrossoverEnabled": 0.0,
    "alignDiffuseEnabled": 0.0,
    "chainPanLeft": 0.0,
    "chainPanRight": 1.0,
    "chainPanLinked": 1.0,
    "chainInvertLeft": 0.0,
    "chainInvertRight": 0.0,
}
SPREAD_CONTROLS = (
    "spreadEnabled", "spreadOffset", "spreadWobble", "spreadWobbleEnabled",
    "spreadCrossover", "spreadCrossoverEnabled", "spreadDiffuseEnabled",
)
SPREAD_SWITCHES = {"spreadEnabled", "spreadWobbleEnabled", "spreadCrossoverEnabled",
                   "spreadDiffuseEnabled"}
PITCH_CONTROL_RANGES = {
    "pitchEnabled": (0.0, 1.0, 0.0),
    "pitchSemitones": (-24.0, 24.0, 0.0),
    "pitchStep": (0.0, 1.0, 1.0),
    "pitchTonality": (1000.0, 20000.0, 20000.0),
    "pitchWindow": (0.0, 3.0, 1.0),
    "pitchMix": (0.0, 1.0, 1.0),
}


def read_compressed_int(data: bytes, offset: int = 0) -> tuple[int, int]:
    """Read a bounded compressed integer."""
    if offset >= len(data):
        raise ValueError("missing compressed integer prefix")
    prefix = data[offset]
    count = prefix & 0x7f
    if count > 4 or offset + 1 + count > len(data):
        raise ValueError("invalid compressed integer length")
    magnitude = int.from_bytes(data[offset + 1:offset + 1 + count], "little")
    return (-magnitude if prefix & 0x80 else magnitude), offset + 1 + count


def read_string(data: bytes, offset: int = 0) -> tuple[str, int]:
    """Read a NUL-terminated UTF-8 stream string with a bounded scan."""
    end = data.find(b"\0", offset)
    if end < 0:
        raise ValueError("unterminated stream string")
    try:
        value = data[offset:end].decode("utf-8")
    except UnicodeDecodeError as error:
        raise ValueError("invalid UTF-8 stream string") from error
    return value, end + 1


def read_variant(data: bytes, offset: int = 0, depth: int = 0) -> tuple[object, int]:
    """Read scalar preset values with strict bounds."""
    size, cursor = read_compressed_int(data, offset)
    if size <= 0 or cursor >= len(data):
        raise ValueError("invalid variant payload length")
    if depth > 32:
        raise ValueError("variant nesting is too deep")
    end = cursor + size
    if end > len(data):
        raise ValueError("variant payload exceeds input")
    marker = data[cursor]
    cursor += 1
    if marker == 1 and end - cursor == 4:
        return int.from_bytes(data[cursor:end], "little", signed=True), end
    if marker == 2 and cursor == end:
        return True, end
    if marker == 3 and cursor == end:
        return False, end
    if marker == 4 and end - cursor == 8:
        return struct.unpack_from("<d", data, cursor)[0], end
    if marker == 5:
        value, next_cursor = read_string(data, cursor)
        if next_cursor != end:
            raise ValueError("string variant has trailing bytes")
        return value, end
    if marker == 6 and end - cursor == 8:
        return int.from_bytes(data[cursor:end], "little", signed=True), end
    if marker == 8:
        return bytes(data[cursor:end]), end
    if marker == 7:
        count, cursor = read_compressed_int(data, cursor)
        if count < 0 or count > 4096:
            raise ValueError("invalid variant array length")
        values = []
        for _ in range(count):
            value, cursor = read_variant(data, cursor, depth + 1)
            values.append(value)
        if cursor != end:
            raise ValueError("array variant has trailing bytes")
        return values, end
    raise ValueError(f"unsupported or malformed variant marker {marker}")


def read_node_header(data: bytes, offset: int, depth: int) -> tuple[str, dict, int, int]:
    if depth > 32:
        raise ValueError("node nesting is too deep")
    node_type, cursor = read_string(data, offset)
    if not node_type:
        raise ValueError("node type is empty")
    prop_count, cursor = read_compressed_int(data, cursor)
    if prop_count < 0 or prop_count > 4096:
        raise ValueError("invalid node property count")
    properties: dict[str, object] = {}
    for _ in range(prop_count):
        name, cursor = read_string(data, cursor)
        if not name or name in properties:
            raise ValueError("invalid or repeated node property")
        properties[name], cursor = read_variant(data, cursor, depth)
    child_count, cursor = read_compressed_int(data, cursor)
    if child_count < 0 or child_count > 4096:
        raise ValueError("invalid node child count")
    return node_type, properties, child_count, cursor


def read_node(data: bytes, offset: int = 0, depth: int = 0) -> tuple[dict[str, object], int]:
    """Read a bounded serialized property node."""
    node_type, properties, child_count, cursor = read_node_header(data, offset, depth)
    children = []
    for _ in range(child_count):
        child, cursor = read_node(data, cursor, depth + 1)
        children.append(child)
    return {"type": node_type, "properties": properties, "children": children}, cursor


def chain_block_types(node: dict[str, object]) -> list[str]:
    """Collect upstream ChainBlock type values in serialized order."""
    result: list[str] = []
    if node["type"] == "ChainBlock":
        value = node["properties"].get("type")
        if not isinstance(value, str):
            raise ValueError("ChainBlock type is not a string")
        result.append(value)
    for child in node["children"]:
        result.extend(chain_block_types(child))
    return result


def active_asset(block: dict[str, object]) -> tuple[int, bytes]:
    """Resolve exactly the embedded asset referenced by a NAM or IR block."""
    model_id = block["properties"].get("activeModelId")
    if type(model_id) is not int:
        raise ValueError("invalid or missing active model ID")
    caches = [child for child in block["children"] if child["type"] == "ModelCache"]
    if len(caches) != 1:
        raise ValueError("expected exactly one embedded model cache")
    matches = [
        item["properties"].get("data")
        for item in caches[0]["children"]
        if item["type"] == "CachedModel"
        and type(item["properties"].get("modelId")) is int
        and item["properties"]["modelId"] == model_id
    ]
    if len(matches) != 1:
        raise ValueError("active model is missing or duplicated in the cache")
    payload = matches[0]
    if not isinstance(payload, bytes) or not 0 < len(payload) <= MAX_ASSET_BYTES:
        raise ValueError("invalid embedded asset size or type")
    return model_id, payload


EQ_TYPES = ("lowcut", "lowshelf", "bell", "highshelf", "highcut")


def encode_block_eq(block: dict) -> bytes:
    """Encode the block's six native EQ bands, preserving bypass and placement."""
    nodes = [child for child in block["children"] if child["type"] == "Eq"]
    if len(nodes) > 1:
        raise ValueError("duplicate EQ settings")
    props = nodes[0]["properties"] if nodes else {}
    children = nodes[0]["children"] if nodes else []
    enabled, pre = props.get("enabled", True), props.get("pre", False)
    if set(props) - {"enabled", "pre"} or type(enabled) is not bool or type(pre) is not bool:
        raise ValueError("invalid EQ bypass or placement")
    if len(children) > len(DEFAULT_EQ_BANDS):
        raise ValueError("too many EQ bands")
    data = bytearray(struct.pack("<I", int(enabled) | (int(pre) << 1)))
    for index, (kind, hz, q) in enumerate(DEFAULT_EQ_BANDS):
        gain = 0.0
        if index < len(children):
            child = children[index]
            values = child["properties"]
            if child["type"] != "Band" or child["children"] or set(values) != {"type", "freqHz", "gainDb", "q"}:
                raise ValueError(f"invalid EQ band {index + 1}")
            kind = values["type"]
            allowed = EQ_TYPES[:2] if index == 0 else EQ_TYPES[-2:] if index == 5 else ("bell",)
            if kind not in allowed:
                raise ValueError(f"unsupported EQ band type at band {index + 1}")
            hz = number(values["freqHz"], 20, 20000, "EQ frequency")
            gain = number(values["gainDb"], -15, 15, "EQ gain")
            q = number(values["q"], .1, 10, "EQ Q")
        data.extend(struct.pack("<I3f", EQ_TYPES.index(kind), hz, gain, q))
    return bytes(data)


def is_empty_insert(node: dict[str, object]) -> bool:
    """Recognize an unconfigured insertion slot generated by the editor."""
    props = node["properties"]
    defaults = {
        "type": "insert", "enabled": True, "normalize": True,
        "slimSize": 0.0, "inputGain": 0.5, "outputGain": 0.5, "mix": 1.0,
    }
    if props.get("irStereo") is True:
        defaults["irStereo"] = True
    return (node["type"] == "ChainBlock" and not node["children"] and
            isinstance(props.get("id"), str) and
            {key: value for key, value in props.items() if key != "id"} == defaults)

BRANCH_LANES = {"ChainBlocks": 0, "HeadChainBlocks": 1, "RightChainBlocks": 2}
MERGE_LANES = {**BRANCH_LANES, "TailChainBlocks": 3}


def is_native_branch(snapshot: dict) -> bool:
    properties = snapshot["properties"]
    return (properties.get("stereoEnabled") is True and properties.get("branched") is True and
            properties.get("branchSide") in ("left", "right") and
            (not properties.get("merged") or
             (properties.get("merged") is True and properties.get("mergeSide") in ("left", "right"))) and
            not any(properties.get(key) for key in ("spreadPre", "branchAfterBlockId")))


def conversion_diagnostics(node: dict[str, object]) -> list[str]:
    """Return explicit blockers for the currently supported native contract."""
    diagnostics: list[str] = []
    supported_blocks = {"nam", "ir"}

    if node["type"] != "T3KPreset":
        diagnostics.append(f"unsupported preset body: {node['type']}")
    snapshots = [child for child in node["children"] if child["type"] == "ChainSnapshot"]
    if len(snapshots) != 1:
        diagnostics.append("expected exactly one chain snapshot")
    native_branch = len(snapshots) == 1 and is_native_branch(snapshots[0])
    native_merge = native_branch and snapshots[0]["properties"].get("merged") is True
    for snapshot in snapshots:
        properties = snapshot["properties"]
        for field in ("stereoEnabled", "branched", "merged", "spreadPre", "branchAfterBlockId"):
            if (properties.get(field) and not (native_branch and field in ("stereoEnabled", "branched")) and
                    not (native_merge and field == "merged")):
                diagnostics.append(f"unsupported routing: {field}")
        lanes = snapshot["children"]
        if sum(lane["type"] == "ChainBlocks" for lane in lanes) != 1:
            diagnostics.append("expected exactly one primary chain lane")
        supported_lanes = MERGE_LANES if native_merge else BRANCH_LANES if native_branch else {"ChainBlocks"}
        if native_branch and any(sum(lane["type"] == name for lane in lanes) != 1 for name in supported_lanes):
            diagnostics.append("expected exactly one of each configured lane")
        for lane in lanes:
            if lane["type"] not in supported_lanes and any(not is_empty_insert(block) for block in lane["children"]):
                diagnostics.append(f"unsupported populated chain lane: {lane['type']}")

    params = [
        param["properties"]
        for group in node["children"] if group["type"] == "Params"
        for param in group["children"]
    ]
    spread_enabled = any(param.get("id") == "spreadEnabled" and param.get("value") != 0
                         for param in params)

    mono_serial = (not diagnostics and
                   snapshots[0]["properties"].get("stereoEnabled") is False)

    def walk(current: dict[str, object]) -> None:
        if is_empty_insert(current):
            return
        if current["type"] == "ChainBlock":
            block_type = current["properties"].get("type")
            if not isinstance(block_type, str) or block_type not in supported_blocks:
                diagnostics.append(f"unsupported block type: {block_type}")
            else:
                try:
                    active_asset(current)
                except ValueError as error:
                    diagnostics.append(f"{block_type} block asset: {error}")
                try:
                    encode_block_eq(current)
                except ValueError as error:
                    diagnostics.append(f"{block_type} block EQ: {error}")
        if current["type"] == "Param":
            fields = current["properties"]
            param_id = fields.get("id")
            value = fields.get("value")
            if isinstance(param_id, str) and param_id in DEFAULT_IMAGE_CONTROLS:
                numeric = type(value) in (int, float)
                native_spread = ((mono_serial or native_branch) and param_id in SPREAD_CONTROLS and numeric and
                                 0 <= value <= 1 and (param_id not in SPREAD_SWITCHES or value in (0, 1)))
                native_balance = ((mono_serial or native_branch) and param_id == "outputBalance" and
                                  numeric and 0 <= value <= 1)
                branch_switch = (native_branch and param_id in {"alignEnabled", "chainInvertLeft",
                                                                 "chainInvertRight"} and
                                 numeric and value in (0, 1))
                native_pan = (native_branch and numeric and 0 <= value <= 1 and
                              (param_id in {"chainPanLeft", "chainPanRight"} or
                               (param_id == "chainPanLinked" and value in (0, 1))))
                merge_alignment = native_merge and param_id == "alignOffset" and numeric and 0 <= value <= 1
                inactive_spread_offset = param_id == "spreadOffset" and not spread_enabled
                # Align runs on two-chain and merged routes only. A mono
                # serial rig can use Spread while its saved Align deck is idle.
                inactive_alignment = mono_serial and param_id == "alignEnabled" and value in (0, 1)
                inactive_offset = mono_serial and param_id == "alignOffset"
                inactive = inactive_alignment or (
                    numeric and (inactive_spread_offset or inactive_offset) and 0.0 <= value <= 1.0
                )
                if not numeric or (not native_spread and not native_balance and not branch_switch and
                                   not native_pan and not merge_alignment and not inactive and
                                   value != DEFAULT_IMAGE_CONTROLS[param_id]):
                    diagnostics.append(f"unsupported image setting: {param_id}")
            elif isinstance(param_id, str) and param_id in PITCH_CONTROL_RANGES:
                low, high, _ = PITCH_CONTROL_RANGES[param_id]
                if (type(value) not in (int, float) or not low <= value <= high or
                        (param_id in {"pitchEnabled", "pitchStep", "pitchWindow"} and int(value) != value)):
                    diagnostics.append(f"unsupported pitch setting: {param_id}")
            elif not isinstance(param_id, str) or param_id not in PRESET_CONTROLS:
                diagnostics.append(f"unsupported parameter: {param_id}")
        for child in current["children"]:
            walk(child)

    walk(node)
    return diagnostics


def read_preset_bytes(path: Path) -> bytes:
    with path.open("rb") as stream:
        data = stream.read(MAX_FILE_BYTES + 1)
    if len(data) > MAX_FILE_BYTES:
        raise ValueError(f"file exceeds {MAX_FILE_BYTES} byte limit")
    return data


def read_preset(path: Path) -> tuple[dict, dict | None, dict | None]:
    return parse_preset(read_preset_bytes(path), path)


def parse_preset(data: bytes, path: Path) -> tuple[dict, dict | None, dict | None]:
    if len(data) < 4:
        raise ValueError("file is shorter than its framing tag")
    tag = data[:4].decode("ascii", "replace")
    result: dict[str, object] = {
        "path": str(path),
        "tag": tag,
        "bytes": len(data),
        "sha256": hashlib.sha256(data).hexdigest(),
    }
    if tag == "T3KH":
        if len(data) < 8:
            raise ValueError("T3KH file is missing its header length")
        header_bytes = struct.unpack_from("<I", data, 4)[0]
        if header_bytes > len(data) - 8:
            raise ValueError("T3KH header extends past the file")
        result["header_bytes"] = header_bytes
        result["body_offset"] = 8 + header_bytes
        body_offset = 8 + header_bytes
        header, header_end = read_node(data[:body_offset], 8)
        body, body_end = read_node(data, body_offset)
        if header_end != body_offset or body_end != len(data):
            raise ValueError("serialized trees do not match framing bounds")
        if header["type"] != "T3KPresetHeader":
            raise ValueError(f"unsupported identity header: {header['type']}")
        result["header_type"] = header["type"]
        result["body_type"] = body["type"]
        result["chain_block_types"] = chain_block_types(body)
        result["conversion_diagnostics"] = conversion_diagnostics(body)
        return result, header, body
    elif tag == "T3KB":
        result["legacy"] = True
        result["conversion_diagnostics"] = ["legacy framing has no supported conversion path"]
    else:
        raise ValueError(f"unsupported framing tag {tag!r}")
    return result, None, None


def inspect(path: Path) -> dict[str, object]:
    return read_preset(path)[0]


def upstream_vst3_state(data: bytes, body_offset: int) -> bytes:
    """Wrap the preset's original parameter and chain trees for upstream rendering."""
    body_type, props, count, cursor = read_node_header(data, body_offset, 0)
    version = props.get("schemaVersion")
    if body_type != "T3KPreset" or type(version) is not int or version != 1:
        raise ValueError("reference export requires a schema 1 preset")
    parts = {}
    for _ in range(count):
        name, contents = read_string(data, cursor)
        _, end = read_node(data, cursor, 1)
        if name in parts or name not in {"ChainSnapshot", "Params"}:
            raise ValueError("reference export requires one chain and one parameter tree")
        parts[name] = data[cursor:end] if name == "ChainSnapshot" else b"PARAMETERS\0" + data[contents:end]
        cursor = end
    if parts.keys() != {"ChainSnapshot", "Params"} or cursor != len(data):
        raise ValueError("reference export requires one chain and one parameter tree")
    # Schema 1, stereo input, and two children. Keep original child bytes intact.
    prefix = (b"T3KBTONE3000State\0\x01\x02"
              b"schemaVersion\0\x01\x05\x01\x01\x00\x00\x00"
              b"inputMode\0\x01\x08\x05Stereo\0\x01\x02")
    return prefix + parts["Params"] + parts["ChainSnapshot"]


def number(value: object, low: float, high: float, field: str) -> float:
    if type(value) not in (int, float) or not low <= value <= high:
        raise ValueError(f"invalid {field}: expected a number in [{low}, {high}]")
    return float(value)


def native_preset(body: dict, *, legacy_branch_input: bool = False) -> bytes:
    """Encode supported serial rigs and tone controls in the native preset format."""
    diagnostics = conversion_diagnostics(body)
    if diagnostics:
        raise ValueError("; ".join(diagnostics))
    if body["properties"].get("schemaVersion") != 1:
        raise ValueError("unsupported preset schema version")
    if any(child["type"] not in {"ChainSnapshot", "Params"} for child in body["children"]):
        raise ValueError("unsupported preset state")
    params = [child for child in body["children"] if child["type"] == "Params"]
    if len(params) > 1:
        raise ValueError("duplicate parameter tree")
    values = {}
    for param in params[0]["children"] if params else []:
        fields = param["properties"]
        key = fields.get("id")
        if (param["type"] != "Param" or param["children"] or not isinstance(key, str) or
                key in values or (key not in PRESET_CONTROLS and key not in DEFAULT_IMAGE_CONTROLS and
                                  key not in PITCH_CONTROL_RANGES)):
            raise ValueError("invalid or duplicate parameter")
        values[key] = fields.get("value")
    controls = []
    for key, (low, high, default) in PRESET_CONTROLS.items():
        value = number(values.get(key, default), low, high, key)
        if key in {"gateEnabled", "toneEqEnabled"} and value not in {0, 1}:
            raise ValueError(f"{key} must be 0 or 1")
        controls.append(math.log(value / low) / math.log(high / low)
                        if key == "gateRelease" else (value - low) / (high - low))

    snapshot = next(child for child in body["children"] if child["type"] == "ChainSnapshot")
    branch = is_native_branch(snapshot)
    merge = branch and snapshot["properties"].get("merged") is True
    lanes = MERGE_LANES if merge else BRANCH_LANES if branch else {"ChainBlocks": 0}
    lane_blocks = [(lanes[lane["type"]], block) for lane in snapshot["children"]
                   if lane["type"] in lanes for block in lane["children"] if not is_empty_insert(block)]
    blocks = [block for _, block in lane_blocks]
    if len(blocks) > 16:
        raise ValueError("the rig exceeds the native block limit")
    header = (b"T3P3" + struct.pack("<8f", *controls[:8])
              if controls[8:] == [0.5, 0.5, 0.5, 1.0]
              else b"T3P4" + struct.pack("<12f", *controls))
    spread = [number(values.get(key, DEFAULT_IMAGE_CONTROLS[key]), 0, 1, key)
              for key in SPREAD_CONTROLS]
    if any(value != DEFAULT_IMAGE_CONTROLS[key] for key, value in zip(SPREAD_CONTROLS, spread)):
        header = b"T3P5" + struct.pack("<19f", *controls, *spread)
    balance = number(values.get("outputBalance", 0.5), 0, 1, "outputBalance")
    if balance != 0.5:
        header = b"T3P6" + struct.pack("<20f", *controls, *spread, balance)
    pitch = []
    edited_pitch = False
    for key, (low, high, default) in PITCH_CONTROL_RANGES.items():
        value = number(values.get(key, default), low, high, key)
        edited_pitch |= value != default
        pitch.append(math.log(value / low) / math.log(high / low)
                     if key == "pitchTonality" else (value - low) / (high - low))
    if edited_pitch:
        header = b"T3P7" + struct.pack("<26f", *controls, *spread, balance, *pitch)
    if not blocks and not branch:
        return header + struct.pack("<4sII", b"T3R1", 0, 0)
    bypass = any(block["properties"].get("enabled", True) is False for block in blocks)
    mono_ir = any(block["properties"].get("type") == "ir" and
                  block["properties"].get("irStereo", True) is False for block in blocks)
    default_eq = encode_block_eq({"children": []})
    block_eq = [encode_block_eq(block) for block in blocks]
    has_eq = branch or any(eq != default_eq for eq in block_eq)
    tag = b"T3R8" if branch else b"T3R7" if has_eq else b"T3R6" if mono_ir else b"T3R5" if bypass else b"T3R4"
    encoded = bytearray(header + struct.pack("<4sI", tag, len(blocks)))
    if branch:
        route = 1 | (2 if snapshot["properties"]["branchSide"] == "right" else 0)
        # A stereo branch takes the left input before the head, even when
        # branching from the right. Preserve the old downmix on v0.0.4 replay.
        if not legacy_branch_input:
            route |= 0x100
        route |= (4 if values.get("chainInvertLeft") else 0) | (8 if values.get("chainInvertRight") else 0)
        route |= 16 if values.get("alignEnabled") else 0
        if merge:
            route |= 32 | (64 if snapshot["properties"]["mergeSide"] == "right" else 0)
        pan = [values.get(key, DEFAULT_IMAGE_CONTROLS[key])
               for key in ("chainPanLeft", "chainPanRight", "chainPanLinked")]
        if pan != [0.0, 1.0, 1.0]:
            route |= 128
        encoded.extend(struct.pack("<I", route))
        if merge:
            encoded.extend(struct.pack("<f", number(values.get("alignOffset", 0.5), 0, 1, "alignOffset")))
        if route & 128:
            encoded.extend(struct.pack("<ffI", pan[0], pan[1], int(pan[2])))
    for (lane, block), eq in zip(lane_blocks, block_eq):
        props = block["properties"]
        enabled = props.get("enabled", True)
        if block["type"] != "ChainBlock" or type(enabled) is not bool:
            raise ValueError("invalid chain entry or enabled flag")
        if any(child["type"] not in {"ModelCache", "Eq"} for child in block["children"]):
            raise ValueError("unsupported block state")
        is_model = props["type"] == "nam"
        stereo_ir = True if is_model else props.get("irStereo", True)
        if type(stereo_ir) is not bool:
            raise ValueError("invalid IR stereo flag")
        model_size = number(props.get("slimSize", 0.0), 0.0, 1.0, "slimSize") if is_model else 0.0
        normalize = props.get("normalize", True) if is_model else False
        if type(normalize) is not bool:
            raise ValueError("invalid normalize flag")
        _, asset = active_asset(block)
        encoded.append(int(not is_model))
        if branch:
            encoded.append(lane)
        encoded.extend(struct.pack(
            "<4fI",
            number(props.get("inputGain", 0.5), 0.0, 1.0, "inputGain"),
            number(props.get("outputGain", 0.5), 0.0, 1.0, "outputGain"),
            number(props.get("mix", 1.0), 0.0, 1.0, "mix"),
            model_size, int(normalize) | (0 if enabled else 2) | (0 if stereo_ir else 4),
        ))
        if has_eq:
            encoded.extend(eq)
        encoded.extend(struct.pack("<I", len(asset)))
        encoded.extend(asset)
    return bytes(encoded)


def embedded_assets(node: dict):
    """Yield only the active NAM and IR payloads in a preset tree."""
    if node["type"] == "ChainBlock":
        kind = node["properties"].get("type")
        if kind in ("nam", "ir"):
            model_id, payload = active_asset(node)
            yield kind, model_id, payload
    for child in node["children"]:
        yield from embedded_assets(child)


def extract_assets(paths: list[Path], destination: Path) -> None:
    """Export a hash-deduplicated fixture library with its preset provenance."""
    destination.mkdir()
    created: list[Path] = []
    try:
        write_asset_library(paths, destination, created)
    except BaseException:
        for path in created:
            path.unlink(missing_ok=True)
        destination.rmdir()
        raise


def write_asset_library(paths: list[Path], destination: Path, created: list[Path]) -> None:
    def write(name: str, contents: bytes) -> None:
        path = destination / name
        with path.open("xb") as stream:
            created.append(path)
            stream.write(contents)

    assets: dict[str, dict] = {}
    for path in paths:
        receipt, _, body = read_preset(path)
        if body is None:
            raise ValueError(f"{path}: legacy framing has no supported extraction path")
        for kind, model_id, payload in embedded_assets(body):
            digest = hashlib.sha256(payload).hexdigest()
            if digest not in assets:
                suffix = "nam" if kind == "nam" else "wav"
                name = f"{digest}.{suffix}"
                write(name, payload)
                assets[digest] = {
                    "file": name, "sha256": digest, "bytes": len(payload),
                    "kind": kind, "sources": [],
                }
            source = {"preset": path.name, "preset_sha256": receipt["sha256"], "model_id": model_id}
            if source not in assets[digest]["sources"]:
                assets[digest]["sources"].append(source)
    write("manifest.json", (json.dumps(list(assets.values()), indent=2) + "\n").encode("utf-8"))


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("paths", nargs="+", type=Path)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--preflight", action="store_true")
    mode.add_argument("--output", type=Path, help="write one supported preset as .tonepreset")
    parser.add_argument("--legacy-branch-input", action="store_true",
                        help="with --output, reproduce the v0.0.4 stereo fold-down for benchmark replay")
    mode.add_argument("--upstream-vst3-state", type=Path,
                      help="write one stereo reference state for the upstream VST3")
    mode.add_argument("--extract-assets", type=Path,
                      help="extract active NAM and IR fixtures into a new directory")
    args = parser.parse_args()
    if args.legacy_branch_input and not args.output:
        parser.error("--legacy-branch-input requires --output")
    if args.extract_assets:
        try:
            extract_assets(args.paths, args.extract_assets)
        except (OSError, ValueError) as error:
            parser.exit(1, f"{error}\n")
        return 0
    destination = args.output or args.upstream_vst3_state
    if destination:
        suffix = ".tonepreset" if args.output else ".state"
        if len(args.paths) != 1 or destination.suffix != suffix:
            parser.error(f"output requires one input and a {suffix} destination")
        try:
            path = args.paths[0]
            data = read_preset_bytes(path)
            item, header, body = parse_preset(data, path)
            if body is None:
                raise ValueError("legacy framing has no supported conversion path")
            output = (native_preset(body, legacy_branch_input=args.legacy_branch_input)
                      if args.output else upstream_vst3_state(data, item["body_offset"]))
            identity = header["properties"]
            receipt = {
                "source_sha256": item["sha256"],
                "output_sha256": hashlib.sha256(output).hexdigest(),
                "id": identity.get("id"),
                "name": identity.get("name"),
            }
            receipt_text = json.dumps(receipt)
            with destination.open("xb") as stream:
                stream.write(output)
            print(receipt_text)
        except (OSError, TypeError, ValueError) as error:
            parser.exit(1, f"{error}\n")
        return 0
    failed = False
    for path in args.paths:
        try:
            item = inspect(path)
        except (OSError, ValueError) as error:
            print(f"INVALID {path}: {error}")
            failed = True
            continue
        fields = " ".join(f"{key}={value}" for key, value in item.items())
        print(f"OK {fields}")
        if args.preflight and item.get("conversion_diagnostics"):
            for diagnostic in item["conversion_diagnostics"]:
                print(f"BLOCKED {path}: {diagnostic}")
            failed = True
    return int(failed)


if __name__ == "__main__":
    raise SystemExit(main())
