"""Strict offline identity checks for the native A2 NAM loader."""

from __future__ import annotations

import math
import struct
from typing import Any, Dict, List


_FLOAT_MAX = 3.4028234663852886e38
_INT_MAX = 2_147_483_647
_KERNELS = (6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 15, 15, 6, 6, 6, 6, 6, 6, 6)
_DILATIONS = (1, 3, 7, 17, 41, 101, 239, 1, 3, 7, 17, 41, 101, 239,
              1, 13, 1, 3, 7, 17, 41, 101, 239)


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
            not _integer(_required(head, "kernel_size"), 16) or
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


def _validate_wavenet(model_value: Any) -> str:
    model = _object(model_value, "model")
    if model.get("architecture") != "WaveNet" or model.get("version") != "0.7.0":
        _fail("invalid WaveNet identity")
    _valid_metadata(model)
    if _float_value(_required(model, "sample_rate"), "sample_rate") != 48000:
        _fail("unsupported sample rate")
    channels = _valid_shape(_required(model, "config"))
    offset = channels
    for kernel in _KERNELS:
        offset += (kernel + 1) * channels * channels + 3 * channels
    scale = offset + 16 * channels + 1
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
    """Validate an already strictly parsed A2 root and return Lite or Full."""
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
    if _float_value(_required(root, "sample_rate"), "sample_rate") != 48000:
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
