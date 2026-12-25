# Copyright 2026 Mozkey contributors
# SPDX-License-Identifier: BSD-3-Clause
"""Build the direct CPU Medium artifact. Input is the pinned upstream bundle."""

import hashlib
import json
import math
from pathlib import Path
import re
import struct

FORMAT = "mozkey-direct-q8-b64-v1"
PACKED_SHA256 = "6eec4f5748f1251a519785556c889349b736f7d3f68364624cdfbe2ef9f2b189"
MATRIX = re.compile(r"lm\.(fwd|rev)\.blocks\.\d+\.(qkv|proj|fc1|fc2)\.weight")


def quantize(data):
    """Match PackedInt8Mat::pack_nxk_f32, including both F32 roundings."""
    if len(data) % 128:
        raise ValueError("Incomplete block")
    scales = bytearray()
    values = bytearray()
    f32 = struct.Struct("<f")
    vector = struct.Struct("<64f")
    block = struct.Struct("<64b")
    for row in struct.iter_unpack("<64e", data):
        peak = max(max(row), -min(row))
        scales.extend(struct.pack("<e", peak))
        step, = f32.unpack(f32.pack(peak / 127))
        inv, = f32.unpack(f32.pack(1 / step if step > 0 else 0))
        scaled = vector.unpack(vector.pack(*(v * inv for v in row)))
        values.extend(block.pack(*map(round, scaled)))
    return scales + values


def pack(source: Path, target: Path, expected: str):
    # Check before interpreting offsets. Stream one matrix at a time.
    with source.open("rb") as src:
        if hashlib.file_digest(src, "sha256").hexdigest() != expected:
            raise ValueError("Medium source differs from pinned model")
        src.seek(0)
        tensors = json.loads(src.read(int.from_bytes(src.read(8), "little")))
        start = src.tell()
        names = sorted(k for k in tensors if k.startswith(("lm.fwd.", "lm.rev.")))
        header = {"__metadata__": {"format": FORMAT}}
        offset = count = 0
        for name in names:
            tensor = tensors[name]
            begin, end = tensor["data_offsets"]
            shape = tensor["shape"]
            if tensor["dtype"] != "F16" or end - begin != math.prod(shape) * 2:
                raise ValueError(name)
            if MATRIX.fullmatch(name):
                n, k = shape
                if k % 64 or n % 16:
                    raise ValueError(name)
                count += 1
                shape = [n, k // 64 * 66]
                kind, size = "I8", math.prod(shape)
            else:
                kind, size = "F16", end - begin
            header[name] = dict(dtype=kind, shape=shape, data_offsets=[offset, offset + size])
            offset += size
        if len(names) != 198 or count != 96:
            raise ValueError("Unexpected Medium architecture")
        desc = json.dumps(header, separators=(",", ":")).encode()
        desc += b" " * (-len(desc) % 8)
        with target.open("xb") as dst:
            dst.write(struct.pack("<Q", len(desc)))
            dst.write(desc)
            for name in names:
                begin, end = tensors[name]["data_offsets"]
                src.seek(start + begin)
                raw = src.read(end - begin)
                dst.write(quantize(raw) if MATRIX.fullmatch(name) else raw)
    with target.open("rb") as result:
        if hashlib.file_digest(result, "sha256").hexdigest() != PACKED_SHA256:
            raise ValueError("Medium output differs from the reference")


def add_loader(crate: Path, model: Path):
    """Only edit a private archive at the pinned engine revision."""
    cpp = crate / "cpp"
    src = cpp / "direct_charlm_sme2.hpp"
    text = src.read_text(encoding="utf-8")
    includes = "/// Direct CPU CharLM executor:"
    load = "            if (!load_charlm_layer_f32("
    if text.count(includes) != 1 or text.count(load) != 1:
        raise ValueError("Review Medium loader against this engine revision")
    text = text.replace(includes, '#include "direct_q8.h"\n\n' + includes)
    text = text.replace(load, """            // Modified by Mozkey contributors. Direct CPU Q8 Medium only.
            if (use_int8) {
                if (is_swiglu || use_rmsnorm ||
                    !LoadMozkeyQ8(tmap, l, D, qkv_out, F, blk)) {
                    err = "invalid Mozkey Medium layer";
                    return false;
                }
                blk.ffn_dim = F;
                max_ffn = std::max(max_ffn, F);
                continue;
            }
""" + load)
    (cpp / "direct_q8.h").write_bytes(Path(__file__).with_name("direct_q8.h").read_bytes())
    src.write_text(text, encoding="utf-8", newline="\n")
    # Bind the CPU Worker to the checked layout, including all offsets, dtypes
    # and the container version. Validate these before handing views to C++.
    with model.open("rb") as f:
        length = int.from_bytes(f.read(8), "little")
        (crate / "src/medium.header").write_bytes(f.read(length))
    for name in ("config.json", "vocab.json"):
        (crate / "src" / name).write_bytes((model.parent / name).read_bytes())
    return f'''const MOZKEY_MEDIUM: Option<(&[u8], &[u8], &[u8], usize)> = Some((
    include_bytes!("medium.header"), include_bytes!("config.json"),
    include_bytes!("vocab.json"), {model.stat().st_size},
));'''
