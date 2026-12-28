#!/usr/bin/env python3
"""Offline identity tests. Set A2_NAM_REFERENCE to exercise the pinned real fixture."""

from __future__ import annotations

import copy
import hashlib
import json
import os
import unittest

from a2_nam_identity import MAX_NAM_BYTES, selected_model_identity, selected_model_kind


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


def encode(obj):
    return json.dumps(obj, ensure_ascii=False, separators=(",", ":")).encode()


def sha(data):
    return hashlib.sha256(data).hexdigest()


def identify(data, index=0, tier="Lite", model_id=None):
    # Synthetic parser tests must reach validation even for malformed bytes.
    return selected_model_identity(data, expected_sha256=sha(data), expected_child_index=index,
                                   expected_tier=tier, expected_model_id=model_id)


class A2NamByteIdentityTests(unittest.TestCase):
    def test_descriptor_vectors_and_raw_spans(self):
        # Known answers from the explicit offset tables in test-gpu-eligibility.cpp
        # and the v1 a2TierId word order, including negative zero and the scale.
        vectors = (
            ("Lite", "9ec910ce15eac1ced3f674619bd1d45be26e3c6cb6a32dd07be2187e1a50bb05"),
            ("Full", "69a8e090d82c86a3e79091377eaf77927d694d0801c3a850140b982074ae80ce"),
        )
        root = make_container()
        root["metadata"] = {"name": 'é\\"}{{[]' * 40, "model": make_child(3)}
        entries = root["config"]["submodels"]
        for entry in entries:
            weights = entry["model"]["weights"]
            weights[:2] = [-0.125, -0.0]
            weights[-1] = 0.1
        data = b"\r\n " + encode(root) + b"\t"
        for i, (tier, fingerprint) in enumerate(vectors):
            model_id = f"tone3000-a2-{tier.lower()}-{i}-{fingerprint}"
            identity = identify(data, i, tier, model_id)
            self.assertEqual(identity.serialized_model_sha256, sha(data))
            self.assertEqual(identity.raw_child_sha256, sha(encode(entries[i]["model"])))
            self.assertEqual(identity.selected_child_index, i)
            self.assertEqual(identity.tier, tier)
            self.assertEqual(identity.fingerprint_sha256, fingerprint)
            self.assertEqual(identity.model_id, model_id)

    def test_pin_covers_whitespace_and_unselected_sibling(self):
        root = make_container()
        data = encode(root)
        original = identify(data)
        root["config"]["submodels"][1]["model"]["weights"][0] = 1.25
        for changed in (data + b"\n", encode(root)):
            with self.assertRaisesRegex(ValueError, "SHA-256 mismatch"):
                selected_model_identity(changed, expected_sha256=sha(data),
                                        expected_child_index=0, expected_tier="Lite")
            updated = identify(changed)
            self.assertEqual(original.model_id, updated.model_id)
            self.assertEqual(original.raw_child_sha256, updated.raw_child_sha256)
            self.assertNotEqual(original.serialized_model_sha256, updated.serialized_model_sha256)

    def test_valid_changed_weights_invalidate_exact_model_id(self):
        root = make_container()
        for index, tier in enumerate(("Lite", "Full")):
            original = identify(encode(root), index, tier)
            root["config"]["submodels"][index]["model"]["weights"][-1] = -0.125
            changed = encode(root)
            updated = identify(changed, index, tier)
            self.assertNotEqual(original.fingerprint_sha256, updated.fingerprint_sha256)
            self.assertNotEqual(original.raw_child_sha256, updated.raw_child_sha256)
            with self.assertRaisesRegex(ValueError, "model ID mismatch"):
                identify(changed, index, tier, original.model_id)

    def test_standalone_binary32_normalization_and_raw_encoding(self):
        child = make_child(3)
        child["weights"][0] = 1.0
        raw = encode(child)
        first = identify(b" " + raw + b"\n")
        self.assertEqual(first.raw_child_sha256, sha(raw))
        child["weights"][0] = 1.00000001
        second = identify(json.dumps(child, indent=1).encode())
        self.assertEqual(first.model_id, second.model_id)
        self.assertNotEqual(first.raw_child_sha256, second.raw_child_sha256)
        child["weights"][0] = -0.0
        self.assertNotEqual(identify(encode(child)).model_id, identify(encode(make_child(3))).model_id)

    def test_native_integer_rounding_at_binary32_midpoint(self):
        child = make_child(3)

        def model_id(weight):
            child["weights"][0] = weight
            return identify(encode(child)).model_id

        for sign in (1, -1):
            midpoint = 2**60 + 2**36
            self.assertEqual(model_id(sign * midpoint), model_id(sign * 2**60))
            self.assertEqual(model_id(sign * (midpoint + 1)), model_id(sign * (2**60 + 2**37)))
            self.assertNotEqual(model_id(sign * midpoint), model_id(sign * (midpoint + 1)))

    def test_ambiguous_names_and_identical_tiers_require_exact_index(self):
        root = make_container()
        entries = root["config"]["submodels"]
        entries[1]["model"] = make_child(3)
        for entry in entries:
            entry["model"]["metadata"]["name"] = "Full Lite"
        data = encode(root)
        first, second = identify(data), identify(data, 1)
        self.assertEqual(first.fingerprint_sha256, second.fingerprint_sha256)
        self.assertNotEqual(first.model_id, second.model_id)
        self.assertEqual(first.raw_child_sha256, second.raw_child_sha256)
        # Identical parsed dictionaries can still have different byte spans.
        raw_child = encode(entries[1]["model"])
        alternate = raw_child.replace(b'"Full Lite"', br'"Full\u0020Lite"')
        prefix, _, suffix = data.rpartition(raw_child)
        varied = prefix + alternate + suffix
        self.assertEqual(identify(varied).raw_child_sha256, sha(raw_child))
        self.assertEqual(identify(varied, 1).raw_child_sha256, sha(alternate))
        self.assertEqual(identify(varied, 1).model_id, second.model_id)
        for name in (first.model_id, "Full Lite", "Lite", second.model_id + "\n",
                     second.model_id.replace("-1-", "-01-"), second.model_id[:-1]):
            with self.assertRaisesRegex(ValueError, "model ID mismatch"):
                identify(data, 1, "Lite", name)
        entries[1]["model"]["weights"][0] = 0.25
        self.assertNotEqual(identify(encode(root), 1).fingerprint_sha256, first.fingerprint_sha256)

    def test_strict_pin_bytes_index_and_tier(self):
        data = encode(make_container())
        for pin in (None, sha(data).upper(), sha(data) + "\n", sha(data)[:-1], "0" * 64):
            with self.assertRaises(ValueError):
                selected_model_identity(data, expected_sha256=pin, expected_child_index=0, expected_tier="Lite")
        for invalid in (None, b"", bytearray(data), data.decode(), make_container()):
            with self.assertRaises(ValueError):
                selected_model_identity(invalid, expected_sha256=sha(data), expected_child_index=0, expected_tier="Lite")
        for index, tier in ((0, "Full"), (1, "Lite"), (0, "LiteFull"), (0, "lite"), (0, None),
                            (True, "Full"), ("1", "Full"), (0.0, "Lite"), (-1, "Full"), (2, "Lite")):
            with self.subTest(index=index, tier=tier), self.assertRaises(ValueError):
                identify(data, index, tier)

    def test_unselected_topology_and_selected_reachability(self):
        root = make_container()
        root["config"]["submodels"][0]["max_value"] = 0
        with self.assertRaisesRegex(ValueError, "unreachable"):
            identify(encode(root))
        root["config"]["submodels"][0]["model"]["config"]["layers"][0]["dilations"][0] = 2
        with self.assertRaisesRegex(ValueError, "kernel or dilation"):
            identify(encode(root), 1, "Full")

    def test_duplicate_keys_even_after_escape_decoding(self):
        data = encode(make_container())
        for token, extra in ((b'"version":', b'"version":"ignored",'),
                             (b'"channels":3', b'"channels":8,'),
                             (b'"channels":8', br'"\u0063hannels":3,'),
                             (b'"loudness":', b'"loudness":null,')):
            changed = data.replace(token, extra + token, 1)
            self.assertEqual(selected_model_kind(json.loads(changed), 0), "Lite")
            with self.assertRaisesRegex(ValueError, "duplicate JSON key"):
                identify(changed)

    def test_nonfinite_numbers_even_in_unused_metadata(self):
        data = encode(make_child(3))
        for token in (b"NaN", b"Infinity", b"-Infinity", b"1e309", b"-1e400"):
            with self.subTest(token=token), self.assertRaisesRegex(ValueError, "nonfinite"):
                identify(data.replace(b'"metadata":{', b'"metadata":{"other":' + token + b','))

    def test_full_utf8_document_required(self):
        data = encode(make_child(3))
        for bad in (data[:-1], data + b"\x00garbage", data + b"\x00", data + b"{}",
                    data + b" trailing", data + b"\xff", b"\xef\xbb\xbf" + data,
                    data.replace(b"null", br'"\ud800"', 1),
                    data.replace(b'"metadata":{', br'"metadata":{"note":"\ud800",'),
                    data.replace(b'"metadata":{', br'"metadata":{"\udfff":1,'),
                    data.replace(b'"metadata":{', b'"metadata":{"other":01,'),
                    data.replace(b'"config":{', b'"config":[', 1),
                    b"null", b"[]", b"{}"):
            with self.assertRaises(ValueError):
                identify(bad)

    def test_evidence_limits(self):
        data = encode(make_child(3))

        def metadata(extra):
            return data.replace(b'"metadata":{', b'"metadata":{"other":' + extra + b',')

        identify(metadata(b"[" * 30 + b"]" * 30))
        for text, message in (
                (metadata(b"[" * 31 + b"]" * 31), "nesting"),
                (metadata(b"[" * 2000 + b"]" * 2000), "nesting"),
                (metadata(b"[0" + b",0" * 262144 + b"]"), "structural tokens"),
                (metadata(b"1" * 129), "number too long"),
                (metadata(b"0." + b"1" * 127), "number too long"),
                (data.ljust(MAX_NAM_BYTES + 1), "bounded NAM bytes")):
            with self.subTest(message=message), self.assertRaisesRegex(ValueError, message):
                identify(text)

    @unittest.skipUnless(os.environ.get("A2_NAM_REFERENCE"), "set A2_NAM_REFERENCE for real A2 fixture")
    def test_pinned_real_a2_pair(self):
        pin = "0c09c293df07f6e0871b4215f6bfc788f57509bf08b0b5a5ed2bbac04fc70967"
        with open(os.environ["A2_NAM_REFERENCE"], "rb") as source:
            data = source.read(MAX_NAM_BYTES + 1)
        vectors = (
            ("Lite", "c6a55d0f7c5fe611e84af4cd00cb253f2a9e167e8046ff856150a260a15304ec",
             "c6b2af108df838d35ae5ef9702a6392844ae75668b917c211663fece0418d77f"),
            ("Full", "8ea6d09275e022df0cefa6bc557b8f4f84154d92d74b5eb4984991fb96e9e1fa",
             "bfe83dd1e3054eedc1ac98c388735ddb379ce1ba70ce2359785d4b965aa73949"),
        )
        for index, (tier, raw_digest, fingerprint) in enumerate(vectors):
            identity = selected_model_identity(data, expected_sha256=pin,
                                               expected_tier=tier, expected_child_index=index)
            self.assertEqual(identity.serialized_model_sha256, pin)
            self.assertEqual(identity.raw_child_sha256, raw_digest)
            self.assertEqual(identity.model_id, f"tone3000-a2-{tier.lower()}-{index}-{fingerprint}")


if __name__ == "__main__":
    unittest.main()
