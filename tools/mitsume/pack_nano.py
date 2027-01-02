# Copyright 2026 Mozkey contributors
# SPDX-License-Identifier: BSD-3-Clause

"""Offline expansion of the pinned direct Nano CPU model for Linux."""

import hashlib
import json
import struct

import build_worker

EXPANDED_SHA256 = "e996838459e3dd1e3c9d242ba8ab214a9d75e7ab513d9dc7b375b09b76a70461"


def _project(tail, projection, rank, width):
    """Replicate load_charlm_emb_f32, including the order of additions."""
    column = struct.Struct(f"<{rank}e")
    weights = list(zip(*column.iter_unpack(projection)))
    row = struct.Struct(f"<{width}f")
    if len(weights) != rank or len(weights[0]) != width:
        raise ValueError("Unexpected Nano projection shape")
    for factors in column.iter_unpack(tail):
        result = (0.0,) * width
        for value, vector in zip(factors, weights):
            # Products of binary16 inputs are exact in binary32. Round the
            # accumulator once per term, with no BLAS reduction/reordering.
            result = row.unpack(row.pack(*(a + value * w
                                           for a, w in zip(result, vector))))
        yield row.pack(*result)


def _expand(data):
    size, = struct.unpack_from("<Q", data)
    header = json.loads(data[8:8 + size])
    payload = memoryview(data)[8 + size:]
    output = {}
    body = bytearray()

    def tensor(entry):
        begin, end = entry["data_offsets"]
        return payload[begin:end]

    def append(name, dtype, shape, content):
        begin = len(body)
        body.extend(content)
        output[name] = dict(dtype=dtype, shape=shape, data_offsets=[begin, len(body)])

    # The direct scorer only requests lm.shared.*. Keep all non-embedding
    # tensors in that namespace byte-for-byte, with their original dtype.
    prefix = "lm.shared."
    head, tail, proj = (header.pop(prefix + part + ".weight")
                        for part in ("emb_head", "emb_tail", "emb_tail_proj"))
    count, width = head["shape"]
    rows, rank = tail["shape"]
    if (proj["shape"] != [width, rank] or
            any(x["dtype"] != "F16" for x in (head, tail, proj))):
        raise ValueError("Unexpected Nano embedding layout")
    table = bytearray()
    for row in struct.iter_unpack(f"<{width}e", tensor(head)):
        table.extend(struct.pack(f"<{width}f", *row))
    for row in _project(tensor(tail), tensor(proj), rank, width):
        table.extend(row)
    append(prefix + "emb.weight", "F32", [count + rows, width], table)
    for name, item in sorted(header.items()):
        if name.startswith(prefix):
            append(name, item["dtype"], item["shape"], tensor(item))
    meta = json.dumps(output, separators=(",", ":")).encode("ascii")
    meta += b" " * (-len(meta) % 8)
    return struct.pack("<Q", len(meta)) + meta + body


def expand(path):
    """Transform a private staged copy, never an installed or source model."""
    data = path.read_bytes()
    if hashlib.sha256(data).hexdigest() != build_worker.NANO_FILES["model.safetensors"]:
        raise ValueError("Unexpected Nano input digest")
    expanded = _expand(data)
    if hashlib.sha256(expanded).hexdigest() != EXPANDED_SHA256:
        raise ValueError("Unexpected expanded Nano digest")
    path.write_bytes(expanded)
