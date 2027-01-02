# Copyright 2026 Mozkey contributors
# SPDX-License-Identifier: BSD-3-Clause

import hashlib
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
import pack_nano as nano


class NanoPackTest(unittest.TestCase):
    def test_accumulator_rounds_at_each_step(self):
        # Cancellation distinguishes binary32 from a single rounded result.
        tail = struct.pack("<3e", 4096, 1, -4096)
        proj = struct.pack("<6e", 4096, 1, 4096, 2, 3, 0)
        result, = nano._project(tail, proj, 3, 2)
        self.assertEqual(struct.unpack("<2f", result), (0, 8195))

    def test_wrong_width(self):
        with self.assertRaisesRegex(ValueError, "projection"):
            list(nano._project(bytes(4), bytes(4), 2, 3))

    def test_layout(self):
        header, body = {}, bytearray()

        def add(name, shape, values):
            start = len(body)
            body.extend(struct.pack(f"<{len(values)}e", *values))
            header[name] = dict(shape=shape, dtype="F16",
                                data_offsets=[start, len(body)])

        add("ignored", [2], [99, 98])
        add("lm.shared.emb_head.weight", [1, 2], [-1, 2])
        add("lm.shared.emb_tail.weight", [2, 1], [3, 4])
        add("lm.shared.emb_tail_proj.weight", [2, 1], [5, -2])
        add("lm.shared.other", [1], [13])
        meta = json.dumps(header).encode()
        data = struct.pack("<Q", len(meta)) + meta + body
        out = nano._expand(data)
        self.assertEqual(nano._expand(data), out)
        size, = struct.unpack_from("<Q", out)
        self.assertEqual(size % 8, 0)
        layout = json.loads(out[8:8 + size])
        self.assertEqual(list(layout), ["lm.shared.emb.weight", "lm.shared.other"])
        self.assertEqual(layout["lm.shared.emb.weight"], dict(
            dtype="F32", shape=[3, 2], data_offsets=[0, 24]))
        self.assertEqual(struct.unpack("<6fe", out[8 + size:]),
                         (-1, 2, 15, -6, 20, -8, 13))

    def test_both_digests_precede_replacement(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "model.safetensors"
            path.write_bytes(b"wrong")
            with patch.object(nano, "_expand", return_value=b"other") as expand:
                with self.assertRaisesRegex(ValueError, "input"):
                    nano.expand(path)
                expand.assert_not_called()
                with patch.dict(nano.build_worker.NANO_FILES,
                                {path.name: hashlib.sha256(b"wrong").hexdigest()}):
                    with self.assertRaisesRegex(ValueError, "expanded"):
                        nano.expand(path)
            self.assertEqual(path.read_bytes(), b"wrong")


if __name__ == "__main__":
    unittest.main()
