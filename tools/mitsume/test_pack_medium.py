# Copyright 2026 Mozkey contributors
# SPDX-License-Identifier: BSD-3-Clause

import hashlib
from pathlib import Path
import struct
import tempfile
import unittest

import pack_medium as medium


class MediumTest(unittest.TestCase):
    def test_binary_layout_and_rounding(self):
        # Scale 1 makes the ties and negative values exact in binary16.
        vals = [127, -127, .5, -.5, 1.5, -1.5, 2.5, -2.5] + [0] * 56
        wire = medium.quantize(struct.pack("<64e", *vals) + bytes(128))
        self.assertEqual(wire[:4], struct.pack("<ee", 127, 0))
        self.assertEqual(wire[4:12], struct.pack("<8b", 127, -127, 0, 0, 2, -2, 2, -2))
        self.assertEqual(wire[12:], bytes(120))

    def test_partial_block(self):
        with self.assertRaises(ValueError):
            medium.quantize(bytes(127))

    def test_unknown_source_is_never_written(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "source"
            target = Path(tmp) / "new"
            src.write_bytes(b"unknown")
            with self.assertRaisesRegex(ValueError, "source"):
                medium.pack(src, target, hashlib.sha256(b"").hexdigest())
            self.assertFalse(target.exists())

    def test_pinned_matrices_only(self):
        for side in ("fwd", "rev"):
            for key in ("qkv", "proj", "fc1", "fc2"):
                self.assertTrue(medium.MATRIX.fullmatch(f"lm.{side}.blocks.0.{key}.weight"))
        for key in ("pruner.blocks.0.qkv.weight", "lm.fwd.emb.weight",
                    "lm.fwd.blocks.0.ln1.weight", "lm.rev.blocks.0.fc2.bias"):
            self.assertFalse(medium.MATRIX.fullmatch(key))


if __name__ == "__main__":
    unittest.main()
