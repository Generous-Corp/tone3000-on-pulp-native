"""Input selection for newly converted and legacy T3R8 presets."""
import struct
import unittest

import inspect_upstream_preset as presets


def preset(side=None, merge=None):
    props = {"stereoEnabled": side is not None, "branched": side is not None,
             "branchSide": side, "merged": merge is not None, "mergeSide": merge}
    lanes = ["ChainBlocks"]
    if side:
        lanes.extend(("HeadChainBlocks", "RightChainBlocks"))
    if merge:
        lanes.append("TailChainBlocks")
    children = [{"type": name, "properties": {}, "children": []} for name in lanes]
    snapshot = {"type": "ChainSnapshot", "properties": props, "children": children}
    return {"type": "T3KPreset", "properties": {"schemaVersion": 1}, "children": [snapshot]}


class BranchInput(unittest.TestCase):
    def test_stereo_branch_always_selects_left(self):
        for side in ("left", "right"):
            for merge in (None, "left", "right"):
                with self.subTest(side=side, merge=merge):
                    data = presets.native_preset(preset(side, merge))
                    start = data.index(b"T3R8") + 8
                    route = struct.unpack_from("<I", data, start)[0]
                    legacy = 1 | (2 if side == "right" else 0)
                    if merge:
                        legacy |= 32 | (64 if merge == "right" else 0)
                    self.assertEqual(route, legacy | 0x100)

    def test_legacy_exports_reproduce_the_original_route_word(self):
        for side in ("left", "right"):
            for merge in (None, "left", "right"):
                with self.subTest(side=side, merge=merge):
                    body = preset(side, merge)
                    expected = bytearray(presets.native_preset(body))
                    expected[expected.index(b"T3R8") + 9] ^= 1
                    self.assertEqual(presets.native_preset(body, legacy_branch_input=True), expected)

    def test_serial_preset_is_unchanged(self):
        body = preset()
        data = presets.native_preset(body)
        self.assertNotIn(b"T3R8", data)
        self.assertEqual(data, presets.native_preset(body, legacy_branch_input=True))


if __name__ == "__main__":
    unittest.main()
