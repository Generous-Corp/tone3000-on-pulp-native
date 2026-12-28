#!/usr/bin/env python3
"""Synthetic offline tests for a2_nam_identity."""

from __future__ import annotations

import copy
import unittest

from a2_nam_identity import selected_model_kind


_KERNELS = [6] * 14 + [15, 15] + [6] * 7
_DILATIONS = [1, 3, 7, 17, 41, 101, 239, 1, 3, 7, 17, 41, 101, 239,
              1, 13, 1, 3, 7, 17, 41, 101, 239]


def make_child(channels):
    """Return a complete valid synthetic 0.7.0 WaveNet child."""
    if channels not in (3, 8):
        raise ValueError("channels must be 3 or 8")
    layer = {
        "input_size": 1,
        "condition_size": 1,
        "channels": channels,
        "bottleneck": channels,
        "kernel_sizes": list(_KERNELS),
        "dilations": list(_DILATIONS),
        "activation": [{"type": "LeakyReLU", "negative_slope": 0.01} for _ in _KERNELS],
        "gating_mode": ["none" for _ in _KERNELS],
        "secondary_activation": [None for _ in _KERNELS],
        "gated": False,
        "groups_input": 1,
        "groups_input_mixin": 1,
        "slimmable": None,
        "layer1x1": {"active": True, "groups": 1},
        "head": {"out_channels": 1, "kernel_size": 16, "head_dilation": 1, "bias": True},
        "head1x1": {"active": False, "groups": 1, "out_channels": 1},
        "conv_pre_film": None,
        "conv_post_film": None,
        "input_mixin_pre_film": None,
        "input_mixin_post_film": None,
        "activation_pre_film": None,
        "activation_post_film": None,
        "layer1x1_post_film": None,
        "head1x1_post_film": None,
    }
    weight_count = channels + sum((kernel + 1) * channels * channels + 3 * channels
                                  for kernel in _KERNELS) + 16 * channels + 2
    return {
        "architecture": "WaveNet",
        "version": "0.7.0",
        "sample_rate": 48000,
        "metadata": {"loudness": None, "input_level_dbu": -18.0, "output_level_dbu": 0},
        "config": {
            "layers": [layer],
            "head": None,
            "head_scale": 1.0,
            "condition_dsp": None,
            "in_channels": 1,
            "out_channels": 1,
        },
        "weights": [0.0] * weight_count,
    }


def make_container():
    return {
        "architecture": "SlimmableContainer",
        "version": "0.7.0",
        "sample_rate": 48000,
        "metadata": None,
        "config": {
            "submodels": [
                {"max_value": 0.375, "model": make_child(3)},
                {"max_value": 1, "model": make_child(8)},
            ],
        },
        "weights": [],
    }


class A2NamIdentityTests(unittest.TestCase):
    def test_standalone_lite_and_full(self):
        self.assertEqual(selected_model_kind(make_child(3), 0), "Lite")
        self.assertEqual(selected_model_kind(make_child(8), 0), "Full")

    def test_container_selects_reachable_siblings(self):
        root = make_container()
        self.assertEqual(selected_model_kind(root, 0), "Lite")
        self.assertEqual(selected_model_kind(root, 1), "Full")

    def test_all_siblings_are_validated(self):
        root = make_container()
        root["config"]["submodels"][1]["model"]["weights"] = []
        with self.assertRaises(ValueError):
            selected_model_kind(root, 0)

    def test_unreachable_child_is_rejected(self):
        root = make_container()
        root["config"]["submodels"] = [
            {"max_value": 2, "model": make_child(3)},
            {"max_value": 3, "model": make_child(8)},
        ]
        self.assertEqual(selected_model_kind(root, 0), "Lite")
        with self.assertRaises(ValueError):
            selected_model_kind(root, 1)

    def test_model_size_must_reach_the_child_as_a_float(self):
        root = make_container()
        siblings = root["config"]["submodels"]
        siblings.append({"model": make_child(3), "max_value": 1.25})
        siblings[0].update(max_value=0.500000001, metadata={"name": "first"})
        siblings[1]["max_value"] = 0.500000002
        with self.assertRaisesRegex(ValueError, "unreachable"):
            selected_model_kind(root, 1)
        self.assertEqual(selected_model_kind(root, 0), "Lite")
        siblings[0]["max_value"] = 1
        siblings[1]["max_value"] = 1.1
        self.assertEqual(selected_model_kind(root, 1), "Full")
        with self.assertRaisesRegex(ValueError, "unreachable"):
            selected_model_kind(root, 2)

    def test_optional_film_forms_are_accepted(self):
        child = make_child(3)
        layer = child["config"]["layers"][0]
        layer["conv_pre_film"] = False
        layer["conv_post_film"] = {"active": False, "groups": 1, "shift": True}
        self.assertEqual(selected_model_kind(child, 0), "Lite")

    def test_shape_types_and_weight_bounds_are_strict(self):
        for path, value in ((["sample_rate"], True),
                            (["config", "layers", 0, "channels"], 3.0),
                            (["config", "head_scale"], 3.4028235e38),
                            (["weights", 0], 3.4028235e38)):
            child = make_child(3)
            target = child
            for key in path[:-1]:
                target = target[key]
            target[path[-1]] = value
            with self.subTest(path=path), self.assertRaises(ValueError):
                selected_model_kind(child, 0)

    def test_expected_index_type_and_standalone_range(self):
        child = make_child(3)
        for index in (True, 0.0, "0", -1, 1):
            with self.subTest(index=index), self.assertRaises(ValueError):
                selected_model_kind(child, index)

    def test_helper_returns_independent_complete_children(self):
        first = make_child(3)
        second = copy.deepcopy(first)
        first["weights"][0] = 1.0
        self.assertEqual(second["weights"][0], 0.0)
        self.assertEqual(len(first["weights"]), 1871)
        self.assertEqual(len(make_child(8)["weights"]), 12146)


if __name__ == "__main__":
    unittest.main()
