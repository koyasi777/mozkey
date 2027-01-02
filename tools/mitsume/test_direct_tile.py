# Copyright 2026 Mozkey contributors
# SPDX-License-Identifier: BSD-3-Clause

"""Test both halves of the Linux x86-64 matrix transpose without a model."""

from pathlib import Path
import platform
import shutil
import subprocess
import sys
import tempfile
import unittest


@unittest.skipUnless(sys.platform == "linux" and platform.machine() == "x86_64"
                     and shutil.which("c++"), "needs a native Linux x86-64 C++ compiler")
class DirectTileTest(unittest.TestCase):
    def test_each_binary16_pattern_survives_unaligned_panel_writes(self):
        source = r"""
#include <cstdint>
#include <initializer_list>
#include <emmintrin.h>
#include "direct_tile.h"

int main() {
  // Run without AVX. No arithmetic on FP16 values is allowed, even for NaNs.
  for (int base = 0; base < 65536; base += 128) {
    alignas(16) uint16_t input[16][8], dst[130]{};
    for (int r = 0; r < 16; ++r)
      for (int c = 0; c < 8; ++c) input[r][c] = base + 8 * r + c;
    for (int half : {0, 8}) {
      __m128i rows[8];
      for (int r = 0; r < 8; ++r)
        rows[r] = _mm_load_si128(reinterpret_cast<const __m128i*>(input[half + r]));
      store_mozkey_f16_tile(rows, dst + 1 + half);
    }
    if (dst[0] || dst[129]) return 1;
    for (int r = 0; r < 16; ++r)
      for (int c = 0; c < 8; ++c)
        if (input[r][c] != dst[1 + 16 * c + r]) return 2;
  }
}
"""
        self.run_kernel(source)

    def test_signed_q8_groups_and_invalid_scales(self):
        # Exercise the exact packer in isolation. The pinned ggml loader
        # provides these panel fields and validates the complete model.
        text = Path(__file__).with_name("direct_q8.h").read_text()
        start = text.index("inline bool PackMozkeyQ8Panel(")
        pack = text[start:text.index("#endif", start)]
        source = r"""
#include <cstddef>
#include <cstdint>
#include <emmintrin.h>

struct MozkeyQ8Matrix {
  const int8_t* values;
  int bad = -1;
  bool Scale(size_t i, float& d) const {
    d = float(i);
    return int(i) != bad;
  }
};
namespace mitsume_cpu {
struct Int8Panel16x64 {
  int8_t q_lo[512], q_hi[512];
  float d[16];
  int32_t wsum128[16];
};
}
""" + pack + r"""
int main() {
  alignas(16) int8_t raw[16 * 3 * 64 + 1]{};
  MozkeyQ8Matrix src{raw + 1};
  mitsume_cpu::Int8Panel16x64 panel{};
  for (int i = 0; i < 16 * 3 * 64; ++i)
    raw[i + 1] = i < 192 ? -128 : i < 384 ? 127 : (i % 256) - 128;
  for (int g = 0; g < 3; ++g) {
    if (!PackMozkeyQ8Panel(src, g, 3, panel)) return 1;
    for (int r = 0; r < 16; ++r) {
      const int group = r * 3 + g;
      if (panel.d[r] != float(group)) return 2;
      const int8_t* p = r < 8 ? panel.q_lo : panel.q_hi;
      int sum = 0;
      for (int j = 0; j < 64; ++j) {
        int value = src.values[group * 64 + j];
        if (value != p[(j / 4) * 32 + (r % 8) * 4 + j % 4]) return 3;
        sum += value;
      }
      if (panel.wsum128[r] != sum * 128) return 4;
      src.bad = group;
      if (PackMozkeyQ8Panel(src, g, 3, panel)) return 5;
      src.bad = -1;
    }
  }
}
"""
        self.run_kernel(source)

    @staticmethod
    def f16_types():
        return r"""
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <emmintrin.h>
#include <vector>
namespace mitsume_cpu {
#include "direct_tile.h"
// Deliberately visit the second range first to catch shared offsets.
template<typename F> void parallel_for_range(int n, int, F fn, int) {
  const int split = n / 3;
  fn(split, n);
  fn(0, split);
}
}
using ggml_fp16_t = uint16_t;
struct MgTensorView {
  const void* data;
  int dtype, ndim;
  int64_t shape[2];
  size_t nbytes;
};
struct Sme2PackedWeight {
  enum class Kind { PackedF16 };
  Kind kind;
  size_t N, K;
  struct {
    int N, K, n_tiles;
    std::vector<ggml_fp16_t> panels;
  } f16_mat;
};
"""

    def test_shared_attention_requires_a_valid_dense_owner(self):
        # Use the full loader. Only the pinned ggml data types are stubbed.
        source = self.f16_types() + r"""
#include <cassert>
#include <string>
#include <unordered_map>
using TensorMap = std::unordered_map<std::string, MgTensorView>;
struct MgCharLMConfig {
  int d_model = 16, attn_map_len = 5, ffn_map_len = 5;
  int attn_map[5] = {0, 1, 0, 1, 0}, ffn_map[5] = {0, 1, 2, 3, 4};
};
struct DirectLMBlock {
  int mozkey_attention_owner = -1, ffn_dim = 0;
  std::vector<float> ln1_w, ln2_w;
  Sme2PackedWeight qkv, proj, fc1, fc2;
};
std::vector<float> view_to_f32(const MgTensorView& view) {
  return std::vector<float>(view.shape[0]);
}
#include "direct_f16.h"

int main() {
  MgCharLMConfig cfg;
  TensorMap t;
  uint16_t data[48*16]{};
  MgTensorView norm{data, 1, 1, {16, 0}, 32};
  MgTensorView matrix{data, 1, 2, {16, 16}, 512};
  for (int i = 0; i < 5; ++i) {
    const std::string id = "." + std::to_string(i) + ".";
    for (auto w : {"ln1.weight", "ln2.weight"}) t["layers" + id + w] = norm;
    for (auto w : {"fc_gate.weight", "fc_up.weight", "fc_down.weight"})
      t["ffns" + id + w] = matrix;
    if (i < 2) {
      t["attns" + id + "qkv.weight"] = {data, 1, 2, {48, 16}, sizeof(data)};
      t["attns" + id + "proj.weight"] = matrix;
    }
  }
  std::vector<DirectLMBlock> blocks(5);
  auto load = [&](int i) { return LoadMozkeyDenseF16(t, cfg, i, 48, blocks); };
  assert(!load(-1) && !load(5));
  // A layer with a private adapter cannot be an owner.
  t["layers.0.adapter"] = norm;
  assert(!load(0));
  assert(load(1) && load(2));
  assert(blocks[2].mozkey_attention_owner == 2);
  assert(!blocks[2].qkv.f16_mat.panels.empty());
  // Reuse must not bypass shape, byte length or per-layer checks.
  t["attns.1.proj.weight"].nbytes--;
  assert(!load(3));
  t["attns.1.proj.weight"] = matrix;
  t["ffns.3.fc_down.weight"].shape[1]--;
  assert(!load(3));
  t["ffns.3.fc_down.weight"] = matrix;
  assert(load(3) && load(4));
  for (int i : {3, 4}) {
    const auto& b = blocks[i];
    assert(b.mozkey_attention_owner == i-2);
    assert(b.qkv.f16_mat.panels.empty() && b.proj.f16_mat.panels.empty());
    assert(!b.fc1.f16_mat.panels.empty() && !b.fc2.f16_mat.panels.empty());
    assert(b.ln1_w.size() == 16 && b.ln2_w.size() == 16);
  }
}
"""
        self.run_kernel(source)

    def test_medium_embedding_preserves_input_tail_but_not_extra_logits(self):
        text = Path(__file__).with_name("direct_f16.h").read_text()
        start = text.index("inline bool PackMozkeyF16(")
        code = text[start:text.index("// Only accept the explicit", start)]
        source = self.f16_types() + code + r"""
int main() {
  // The last output tile can mask rows which still exist in the input table.
  constexpr int n = 48, d = 24;
  std::vector<uint8_t> bytes(1 + 2*n*d);
  std::vector<uint16_t> original(n*d);
  for (int i = 0; i < n*d; ++i) original[i] = static_cast<uint16_t>(i * 131 + 32768);
  MgTensorView v{bytes.data() + 1, 1, 2, {n,d}, 2*n*d};
  Sme2PackedWeight h;
  MozkeyMediumEmbedding rows;
  for (int limit = 1; limit <= n; ++limit) {
    std::memcpy(bytes.data() + 1, original.data(), v.nbytes);
    if (!LoadMozkeyMediumEmbedding(v,limit,d,rows,h)) return 1;
    std::fill(bytes.begin(),bytes.end(),0);
    const auto& m = h.f16_mat;
    if (rows.tail.size() != (n-limit)*d || rows.row.size() != d) return 12;
    for (int r = n-1; r >= 0; --r) {
      const auto* row = rows.Lookup(h, r);
      if (std::memcmp(row, original.data() + r*d, d*2)) return 13;
    }
    if (m.n_tiles != (limit+15)/16 ||
        h.N != limit || m.N != limit || h.K != d || m.K != d ||
        m.panels.size() != m.n_tiles * 16 * d) return 2;
    for (int r = 0; r < m.n_tiles*16; ++r) {
      for (int c = 0; c < d; ++c) {
        uint16_t x = r < limit ? original[r*d + c] : 0;
        if (m.panels[(r/16)*16*d + c*16 + r%16] != x) return 3;
      }
    }
  }
  auto bad = [&](MgTensorView t) { return LoadMozkeyMediumEmbedding(t,17,d,rows,h); };
  auto t = v; t.data = nullptr; if (bad(t)) return 4;
  t = v; --t.nbytes; if (bad(t)) return 5;
  t = v; ++t.dtype; if (bad(t)) return 6;
  t = v; ++t.ndim; if (bad(t)) return 7;
  t = v; t.shape[0] = 31; t.nbytes = 2*31*d; if (bad(t)) return 8;
  t = v; t.shape[0] = int64_t{1} << 40; if (bad(t)) return 9;
  t = v; --t.shape[1]; if (bad(t)) return 10;
  for (int lim : {INT32_MIN,-1,0,n+1,INT32_MAX}) {
    if (LoadMozkeyMediumEmbedding(v,lim,d,rows,h)) return 11;
  }
}
"""
        self.run_kernel(source)

    def test_medium_batch_keeps_layers_disjoint_and_rejects_any_failed_chunk(self):
        text = Path(__file__).with_name("direct_q8.h").read_text()
        start = text.index("struct MozkeyQ8Batch {")
        batch = text[start:text.index("inline bool LoadMozkeyQ8(", start)]
        source = r"""
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <thread>
#include <vector>

namespace mitsume_cpu {
struct PackedInt8Mat {
  int ng = 0, n_tiles = 0;
  std::vector<int> panels;
};
template<typename F> void parallel_for_range(int n, int, F fn, int) {
  // Deliberately split within a layer. Returning from one range must not
  // overwrite another range's status or expose a partially loaded model.
  std::thread worker([&] { fn(13, n); });
  fn(0, 13);
  worker.join();
}
}
struct MozkeyQ8Matrix { int tag; };
int failed = -1;
bool PackMozkeyQ8Panel(const MozkeyQ8Matrix& m, size_t start, size_t stride,
                       int& panel) {
  assert(panel == -1);
  panel = 10000 * m.tag + int(start + stride);
  return m.tag != failed;
}
""" + batch + r"""
int main() {
  MozkeyQ8Batch batch;
  assert(!batch.Pack());
  mitsume_cpu::PackedInt8Mat dst[48];
  for (int i = 0; i < 48; ++i) {
    dst[i].ng = 1 + i % 4;
    dst[i].n_tiles = 1 + i % 3;
    batch.matrices.push_back({{i}, &dst[i]});
  }
  for (failed = -1; failed < 48; ++failed) {
    for (auto& d : dst) d.panels.assign(d.n_tiles * d.ng, -1);
    assert(batch.Pack() == (failed == -1));
    if (failed >= 0) continue;
    for (int i = 0; i < 48; ++i) {
      const auto& d = dst[i];
      for (int j = 0; j < d.n_tiles * d.ng; ++j) {
        const int expected = 10000 * i + (j / d.ng) * d.ng * 16 + j % d.ng + d.ng;
        assert(d.panels[j] == expected);
      }
    }
  }
}
"""
        self.run_kernel(source)

    @staticmethod
    def run_kernel(source):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "check"
            subprocess.run(["c++", "-std=c++17", "-O2", "-pthread", "-msse2", "-mno-avx",
                            "-I", Path(__file__).resolve().parent, "-x", "c++",
                            "-", "-o", binary], input=source, text=True, check=True)
            subprocess.run([binary], check=True)
