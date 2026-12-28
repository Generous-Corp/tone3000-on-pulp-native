"""Strict offline identity checks for the native A2 NAM loader."""

from __future__ import annotations

import hashlib
import json
import math
import re
import struct
from dataclasses import dataclass
from typing import Any, Dict, Iterator, List, Optional


_FLOAT_MAX = 3.4028234663852886e38
_INT_MAX = 2_147_483_647
_SAMPLE_RATE = 48000
_BLOCK_SIZE = 128
_HEAD_KERNEL = 16
_KERNELS = (6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 15, 15, 6, 6, 6, 6, 6, 6, 6)
_DILATIONS = (1, 3, 7, 17, 41, 101, 239, 1, 3, 7, 17, 41, 101, 239,
              1, 13, 1, 3, 7, 17, 41, 101, 239)

# Offline evidence limits. File callers can read at most MAX_NAM_BYTES + 1
# bytes to detect overflow. The structural budget also bounds flat arrays.
MAX_NAM_BYTES = 8 * 1024 * 1024
_MAX_DEPTH = 32
_MAX_STRUCTURAL_TOKENS = 262_144
_MAX_NUMBER_LENGTH = 128


@dataclass(frozen=True)
class A2NamIdentity:
    """A native model ID and its provenance in one pinned document."""

    serialized_model_sha256: str
    selected_child_index: int
    tier: str
    raw_child_sha256: str
    fingerprint_sha256: str

    @property
    def model_id(self) -> str:
        return f"tone3000-a2-{self.tier.lower()}-{self.selected_child_index}-{self.fingerprint_sha256}"


def _fail(message: str) -> None:
    raise ValueError(message)


def _required(obj: Dict[str, Any], key: str) -> Any:
    if key not in obj:
        _fail("missing " + key)
    return obj[key]


def _object(value: Any, name: str) -> Dict[str, Any]:
    if not isinstance(value, dict):
        _fail("expected object for " + name)
    return value


def _only_keys(obj: Any, keys: tuple[str, ...], name: str) -> Dict[str, Any]:
    obj = _object(obj, name)
    if any(key not in keys for key in obj):
        _fail("unexpected key in " + name)
    return obj


def _integer(value: Any, expected: int) -> bool:
    return type(value) is int and value == expected


def _optional_one(obj: Dict[str, Any], key: str) -> bool:
    return key not in obj or _integer(obj[key], 1)


def _float_value(value: Any, name: str) -> float:
    if type(value) not in (int, float):
        _fail("expected number for " + name)
    try:
        result = float(value)
    except (OverflowError, ValueError):
        _fail("invalid number for " + name)
    if not math.isfinite(result):
        _fail("nonfinite number for " + name)
    return result


def _finite_float(value: Any, name: str) -> float:
    result = _float_value(value, name)
    if abs(result) > _FLOAT_MAX:
        _fail("out-of-range float for " + name)
    return result


def _float32(value: Any) -> float:
    try:
        return struct.unpack("<f", struct.pack("<f", float(value)))[0]
    except (OverflowError, ValueError, struct.error):
        _fail("out-of-range float32")


def _valid_metadata(model: Dict[str, Any]) -> None:
    metadata = model.get("metadata")
    if metadata is None:
        return
    metadata = _object(metadata, "metadata")
    for key in ("loudness", "input_level_dbu", "output_level_dbu"):
        if key in metadata and metadata[key] is not None:
            _finite_float(metadata[key], "metadata." + key)


def _valid_shape(config_value: Any) -> int:
    config = _only_keys(config_value,
                        ("layers", "head", "head_scale", "condition_dsp",
                         "in_channels", "out_channels"), "config")
    if not _optional_one(config, "in_channels") or not _optional_one(config, "out_channels"):
        _fail("invalid config channel count")
    _finite_float(_required(config, "head_scale"), "head_scale")
    if ("head" in config and config["head"] is not None) or (
            "condition_dsp" in config and config["condition_dsp"] is not None):
        _fail("unsupported config component")

    layers = _required(config, "layers")
    if not isinstance(layers, list) or len(layers) != 1:
        _fail("expected one layer")
    layer = _only_keys(layers[0],
                       ("input_size", "condition_size", "channels", "bottleneck",
                        "kernel_sizes", "dilations", "activation", "gating_mode",
                        "gated", "secondary_activation", "layer1x1", "head", "head1x1",
                        "groups_input", "groups_input_mixin", "slimmable",
                        "conv_pre_film", "conv_post_film", "input_mixin_pre_film",
                        "input_mixin_post_film", "activation_pre_film",
                        "activation_post_film", "layer1x1_post_film",
                        "head1x1_post_film"), "layer")
    channels_value = _required(layer, "channels")
    if not _integer(channels_value, 3) and not _integer(channels_value, 8):
        _fail("unsupported channels")
    channels = channels_value
    if not _integer(_required(layer, "input_size"), 1) or not _integer(
            _required(layer, "condition_size"), 1) or not _integer(
            _required(layer, "bottleneck"), channels):
        _fail("invalid layer dimensions")
    if not _optional_one(layer, "groups_input") or not _optional_one(layer, "groups_input_mixin"):
        _fail("invalid input groups")
    if "gated" in layer and layer["gated"] is not False:
        _fail("gating is enabled")
    if "slimmable" in layer and layer["slimmable"] is not None:
        _fail("slimmable layer is enabled")

    residual = _only_keys(_required(layer, "layer1x1"), ("active", "groups"), "layer1x1")
    if residual.get("active") is not True or not _optional_one(residual, "groups"):
        _fail("invalid residual projection")
    head = _only_keys(_required(layer, "head"),
                      ("out_channels", "kernel_size", "head_dilation", "bias"), "head")
    if (not _integer(_required(head, "out_channels"), 1) or
            not _integer(_required(head, "kernel_size"), _HEAD_KERNEL) or
            not _optional_one(head, "head_dilation") or
            head.get("bias") is not True):
        _fail("invalid head")

    if "head1x1" in layer and layer["head1x1"] is not None:
        projection = _only_keys(layer["head1x1"], ("active", "groups", "out_channels"), "head1x1")
        if projection.get("active") is not False or not _optional_one(projection, "groups"):
            _fail("invalid head projection")
        if "out_channels" in projection:
            value = projection["out_channels"]
            if type(value) is not int or not 0 < value <= _INT_MAX:
                _fail("invalid head projection dimensions")

    for key, value in layer.items():
        if not key.endswith("_film") or value is None or value is False:
            continue
        film = _only_keys(value, ("active", "groups", "shift"), key)
        if film.get("active") is not False or not _optional_one(film, "groups"):
            _fail("invalid FiLM component")
        if "shift" in film and type(film["shift"]) is not bool:
            _fail("invalid FiLM shift")

    kernels = _required(layer, "kernel_sizes")
    dilations = _required(layer, "dilations")
    activations = _required(layer, "activation")
    if (not isinstance(kernels, list) or len(kernels) != len(_KERNELS) or
            not isinstance(dilations, list) or len(dilations) != len(_DILATIONS) or
            not isinstance(activations, list) or len(activations) != len(_KERNELS)):
        _fail("invalid layer arrays")
    for index, activation_value in enumerate(activations):
        activation = _only_keys(activation_value, ("type", "negative_slope"), "activation")
        if activation.get("type") != "LeakyReLU":
            _fail("invalid activation type")
        slope = _finite_float(_required(activation, "negative_slope"), "negative_slope")
        if abs(_float32(slope) - _float32(0.01)) > 1e-7:
            _fail("invalid negative slope")
        if not _integer(kernels[index], _KERNELS[index]) or not _integer(
                dilations[index], _DILATIONS[index]):
            _fail("invalid kernel or dilation")

    for key in ("gating_mode", "secondary_activation"):
        if key not in layer or layer[key] is None:
            continue
        values = layer[key]
        if not isinstance(values, list) or len(values) != len(_KERNELS):
            _fail("invalid " + key)
        for value in values:
            if key == "gating_mode" and value != "none":
                _fail("invalid gating mode")
            if key == "secondary_activation" and value is not None:
                _fail("invalid secondary activation")
    return channels


def _layout(channels: int) -> tuple[List[int], int, int]:
    offsets = []
    offset = channels
    for kernel in _KERNELS:
        offsets.append(offset)
        offset += (kernel + 1) * channels * channels + 3 * channels
    return offsets, offset, offset + _HEAD_KERNEL * channels + 1


def _validate_wavenet(model_value: Any) -> str:
    model = _object(model_value, "model")
    if model.get("architecture") != "WaveNet" or model.get("version") != "0.7.0":
        _fail("invalid WaveNet identity")
    _valid_metadata(model)
    if _float_value(_required(model, "sample_rate"), "sample_rate") != _SAMPLE_RATE:
        _fail("unsupported sample rate")
    channels = _valid_shape(_required(model, "config"))
    _, _, scale = _layout(channels)
    weights = _required(model, "weights")
    if not isinstance(weights, list) or len(weights) != scale + 1:
        _fail("invalid weight count")
    for weight in weights:
        _finite_float(weight, "weight")
    return "Lite" if channels == 3 else "Full"


def _reachable(index: int, thresholds: List[float]) -> bool:
    # The host persists model size as binary32. Require an actual value
    # in [0, 1] that meets this sibling's strict upper bound. The last
    # sibling also accepts 1 when its threshold is exactly 1.
    lower = max(0.0, thresholds[index - 1]) if index else 0.0
    if lower > 1:
        return False
    first = _float32(lower)
    if first < lower:
        bits = struct.unpack("<I", struct.pack("<f", first))[0]
        first = struct.unpack("<f", struct.pack("<I", bits + 1))[0]
    return index == len(thresholds) - 1 or first < thresholds[index]


def selected_model_kind(root: dict, expected_child_index: int) -> str:
    """Return Lite or Full for a parsed root. This checks structure only."""
    if not isinstance(root, dict):
        _fail("root must be an object")
    if type(expected_child_index) is not int or expected_child_index < 0:
        _fail("expected child index must be a nonnegative integer")
    architecture = root.get("architecture")
    if architecture == "WaveNet":
        if expected_child_index != 0:
            _fail("standalone child index must be zero")
        return _validate_wavenet(root)
    if architecture != "SlimmableContainer" or root.get("version") != "0.7.0":
        _fail("invalid container identity")
    _valid_metadata(root)
    weights = _required(root, "weights")
    if not isinstance(weights, list) or weights:
        _fail("container weights must be empty")
    if _float_value(_required(root, "sample_rate"), "sample_rate") != _SAMPLE_RATE:
        _fail("unsupported sample rate")
    config = _only_keys(_required(root, "config"), ("submodels", "in_channels", "out_channels"), "container config")
    if not _optional_one(config, "in_channels") or not _optional_one(config, "out_channels"):
        _fail("invalid container channel count")
    entries = _required(config, "submodels")
    if not isinstance(entries, list) or not entries:
        _fail("expected container siblings")
    if expected_child_index >= len(entries):
        _fail("expected child index is out of range")

    thresholds: List[float] = []
    previous = -math.inf
    kinds: List[str] = []
    for entry_value in entries:
        entry = _object(entry_value, "submodel")
        threshold = _float_value(_required(entry, "max_value"), "max_value")
        if threshold <= previous:
            _fail("submodel thresholds must increase")
        thresholds.append(threshold)
        previous = threshold
        kinds.append(_validate_wavenet(_required(entry, "model")))
    if thresholds[-1] < 1:
        _fail("last submodel threshold must reach one")
    if not _reachable(expected_child_index, thresholds):
        _fail("expected child index is unreachable")
    return kinds[expected_child_index]


def _object_spans(data: bytes) -> List[tuple[int, int]]:
    """Bound JSON before decoding and record object byte ranges in closing order."""
    stack = []
    spans = []
    quoted = escaped = False
    tokens = 0
    for pos, byte in enumerate(data):
        if quoted:
            if escaped:
                escaped = False
            elif byte == ord("\\"):
                escaped = True
            elif byte == ord('"'):
                quoted = False
            continue
        if byte == ord('"'):
            quoted = True
        elif byte in b"{}[],:":
            tokens += 1
            if tokens > _MAX_STRUCTURAL_TOKENS:
                _fail("too many JSON structural tokens")
            if byte in b"{[":
                if len(stack) >= _MAX_DEPTH:
                    _fail("JSON nesting limit exceeded")
                stack.append(pos)
            elif byte in b"}]":
                opening = ord("{") if byte == ord("}") else ord("[")
                if not stack or data[stack[-1]] != opening:
                    _fail("unmatched JSON delimiter")
                start = stack.pop()
                if byte == ord("}"):
                    spans.append((start, pos + 1))
    if stack or quoted:
        _fail("incomplete JSON document")
    return spans


def _unique_object(pairs: list) -> dict:
    obj = dict(pairs)
    if len(obj) != len(pairs):
        _fail("duplicate JSON key")
    return obj


def _number(token: str) -> int | float:
    if len(token) > _MAX_NUMBER_LENGTH:
        _fail("JSON number too long")
    if token.lstrip("-").isdigit():
        number = int(token)
        # The native JSON reader falls back to double outside its integer range.
        if -(1 << 63) <= number < (1 << 64):
            return number
    value = float(token)
    if not math.isfinite(value):
        _fail("nonfinite JSON number")
    return value


def _objects_in_closing_order(value: Any) -> Iterator[dict]:
    # json.loads preserves source order. Visit children before their parent to
    # match closing braces even for identical siblings or decoys in metadata.
    if isinstance(value, dict):
        for key, item in value.items():
            key.encode("utf-8")
            yield from _objects_in_closing_order(item)
        yield value
    elif isinstance(value, list):
        for item in value:
            yield from _objects_in_closing_order(item)
    elif isinstance(value, str):
        # Python accepts unpaired surrogate escapes. The native reader does not.
        value.encode("utf-8")


def _weight_float(value: int | float) -> float:
    if type(value) is int and abs(value) > 2**53:
        # Native int64/uint64 -> float is a single rounding. Going through
        # Python's binary64 first can lose the deciding bit near a midpoint.
        shift = abs(value).bit_length() - 24
        significand, remainder = divmod(abs(value), 1 << shift)
        half = 1 << (shift - 1)
        if remainder > half or (remainder == half and significand & 1):
            significand += 1
        return math.copysign(significand << shift, value)
    return float(value)


def _fingerprint(model: dict) -> str:
    """A2GpuPreparation.hpp a2TierId v1, after full shape validation."""
    channels = model["config"]["layers"][0]["channels"]
    offsets, head, scale = _layout(channels)
    weights = model["weights"]
    digest = hashlib.sha256(struct.pack("<6I", 1, channels, _SAMPLE_RATE, _BLOCK_SIZE,
                                        _HEAD_KERNEL, len(offsets)))
    for layer in zip(_KERNELS, _DILATIONS, offsets):
        digest.update(struct.pack("<3I", *layer))
    digest.update(struct.pack("<3I", head, scale, len(weights)))
    digest.update(struct.pack(f"<{len(weights)}f", *map(_weight_float, weights)))
    return digest.hexdigest()


def selected_model_identity(data: bytes, *, expected_sha256: str, expected_child_index: int,
                            expected_tier: str, expected_model_id: Optional[str] = None) -> A2NamIdentity:
    """Verify independently pinned .nam bytes and a declared zero-based selection.

    The document hash includes all whitespace. The raw child hash covers its
    opening through closing brace. Only the normalized descriptor and binary32
    weights enter the fingerprint. Supply expected_model_id to check a receipt.
    Names in metadata never select a child. Invalid evidence raises ValueError.
    """
    if type(data) is not bytes or not 0 < len(data) <= MAX_NAM_BYTES:
        _fail("expected nonempty bounded NAM bytes")
    if type(expected_sha256) is not str or not re.fullmatch("[0-9a-f]{64}", expected_sha256):
        _fail("invalid NAM SHA-256 pin")
    digest = hashlib.sha256(data).hexdigest()
    if digest != expected_sha256:
        _fail("NAM SHA-256 mismatch")
    if type(expected_tier) is not str or expected_tier not in ("Lite", "Full"):
        _fail("invalid expected tier")

    spans = _object_spans(data)
    root = json.loads(data.decode("utf-8"), object_pairs_hook=_unique_object,
                      parse_int=_number, parse_float=_number, parse_constant=_number)
    tier = selected_model_kind(root, expected_child_index)
    if tier != expected_tier:
        _fail("selected serialized child disagrees with requested tier")
    model = root
    if root["architecture"] == "SlimmableContainer":
        model = root["config"]["submodels"][expected_child_index]["model"]
    raw_digest = None
    for obj, (start, end) in zip(_objects_in_closing_order(root), spans):
        if obj is model:
            raw_digest = hashlib.sha256(data[start:end]).hexdigest()
    if raw_digest is None:
        _fail("missing selected child byte range")
    identity = A2NamIdentity(digest, expected_child_index, tier, raw_digest, _fingerprint(model))
    if expected_model_id is not None and (
            type(expected_model_id) is not str or identity.model_id != expected_model_id):
        _fail("selected child model ID mismatch")
    return identity
