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


def add_ggml_loader(source: Path):
    """Use the same B64 input on CPUs that dispatch through ggml."""
    text = source.read_text(encoding="utf-8")

    def replace(anchor, new):
        nonlocal text
        if text.count(anchor) != 1:
            raise ValueError("Review the ggml Medium loader against this engine revision")
        text = text.replace(anchor, new)

    replace("        if (!load_charlm_layer_f32(", """        // Modified by Mozkey contributors. The Rust adapter validates
        // the entire Medium layout. Leave the upstream Nano path intact.
        const bool packed = cfg->quant_mode == MG_QUANT_Q8_0;
        if (packed) {
            const auto* fc = get_req("blocks." + std::to_string(i) + ".fc1.weight");
            if (!fc || fc->ndim != 2 || fc->shape[0] <= 0 || fc->shape[0] > INT32_MAX ||
                cfg->device_mode != MG_DEVICE_CPU || !lm->runner.is_cpu ||
                lm->is_swiglu || lm->use_rmsnorm ||
                !LoadMozkeyNorms(tmap, i, D, ln1w, ln1b, ln2w, ln2b)) {
                set_err(err_buf, err_cap, "invalid Mozkey Medium layer");
                delete lm; return nullptr;
            }
            F = static_cast<int32_t>(fc->shape[0]);
        } else if (!load_charlm_layer_f32(""")
    upload = "        uploads.emplace_back(blk.qkv_w, std::move(w_qkv));"
    replace(upload, "        if (packed) continue;\n" + upload)
    anchor = "        upload_tensor_f32(kv.first, kv.second.data());\n    }\n"
    replace(anchor, anchor + """    if (cfg->quant_mode == MG_QUANT_Q8_0) {
        for (int i = 0; i < cfg->layers; ++i) {
            auto& b = lm->blocks[i];
            if (!UploadMozkeyQ8(tmap, i, "qkv.weight", b.qkv_w) ||
                !UploadMozkeyQ8(tmap, i, "proj.weight", b.proj_w) ||
                !UploadMozkeyQ8(tmap, i, "fc1.weight", b.fc1_w) ||
                !UploadMozkeyQ8(tmap, i, "fc2.weight", b.fc2_w)) {
                set_err(err_buf, err_cap, "invalid Mozkey Medium matrix");
                delete lm; return nullptr;
            }
        }
        lm->runner.name += "+b64-packed";
    }
""")
    source.write_text(text, encoding="utf-8", newline="\n")


def add_loader(crate: Path, model: Path):
    """Only edit a private archive at the pinned engine revision."""
    cpp = crate / "cpp"
    src = cpp / "direct_charlm_sme2.hpp"
    text = src.read_text(encoding="utf-8")
    includes = "/// Direct CPU CharLM executor:"
    load = "        blocks.resize(L);\n        for (int32_t l = 0; l < L; ++l) {"
    if text.count(includes) != 1 or text.count(load) != 1:
        raise ValueError("Review Medium loader against this engine revision")
    text = text.replace(includes, '#include "direct_q8.h"\n\n' + includes)
    text = text.replace(load, """        blocks.resize(L);
        // Modified by Mozkey contributors. Direct CPU Q8 Medium only.
        if (cfg.quant_mode == MG_QUANT_Q8_0) {
            MozkeyQ8Batch batch;
            for (int32_t l = 0; l < L; ++l) {
                if (is_swiglu || use_rmsnorm ||
                    !LoadMozkeyQ8(tmap, l, D, qkv_out, F_default, use_sme2, blocks[l], batch)) {
                    err = "invalid Mozkey Medium layer";
                    return false;
                }
                blocks[l].ffn_dim = F_default;
            }
            if (!batch.Pack()) {
                err = "invalid Mozkey Medium panels";
                return false;
            }
            max_ffn = F_default;
        } else for (int32_t l = 0; l < L; ++l) {""")
    (cpp / "direct_q8.h").write_bytes(Path(__file__).with_name("direct_q8.h").read_bytes())
    src.write_text(text, encoding="utf-8", newline="\n")
    add_ggml_loader(cpp / "ggml_charlm.cpp")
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
