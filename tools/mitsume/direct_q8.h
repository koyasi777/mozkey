// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause
//
// Included once inside mitsume_ggml, after DirectLMBlock. Only the private
// CPU build uses this adapter. Keep platform-specific panel layout off disk.

inline bool LoadMozkeyQ8(const TensorMap& tensors, int layer, int dim,
                         int qkv, int ffn, DirectLMBlock& block) {
  const std::string prefix = "blocks." + std::to_string(layer) + ".";
  const auto norm = [&](const char* name, std::vector<float>& dst) {
    const auto it = tensors.find(prefix + name);
    if (it == tensors.end()) return false;
    const auto& v = it->second;
    if (v.dtype != 1 || v.ndim != 1 || v.shape[0] != dim ||
        v.nbytes != static_cast<size_t>(dim) * 2) return false;
    dst = view_to_f32(v);
    return true;
  };
  const auto matrix = [&](const char* name, int n, int k, Sme2PackedWeight& dst) {
    const auto it = tensors.find(prefix + name);
    if (it == tensors.end() || n <= 0 || k <= 0 || n % 16 || k % 64) return false;
    const auto& v = it->second;
    const size_t groups = static_cast<size_t>(n) * (k / 64);
    if (v.dtype != 2 || v.ndim != 2 || v.shape[0] != n ||
        v.shape[1] != k / 64 * 66 || v.nbytes != groups * 66) return false;
    dst.kind = Sme2PackedWeight::Kind::Int8Q8;
    auto& mat = dst.int8_mat;
    dst.N = mat.N = n;
    dst.K = mat.K = k;
    mat.ng = k / 64;
    mat.n_tiles = n / 16;
    mat.panels.resize(groups / 16);
    const auto* raw = static_cast<const uint8_t*>(v.data);
    // Row-major F16 block maxima, followed by row-major signed bytes.
    for (int row = 0; row < n; ++row) {
      const int lane = row % 16;
      for (int g = 0; g < mat.ng; ++g) {
        auto& panel = mat.panels[(row / 16) * mat.ng + g];
        const size_t i = static_cast<size_t>(row) * mat.ng + g;
        ggml_fp16_t peak;
        std::memcpy(&peak, raw + 2 * i, 2);
        panel.d[lane] = ggml_fp16_to_fp32(peak) / 127.0f;
        const auto* src = raw + 2 * groups + i * 64;
        auto* q = (lane < 8 ? panel.q_lo : panel.q_hi) + (lane % 8) * 4;
        int sum = 0;
        for (int j = 0; j < 16; ++j) {
          std::memcpy(q + 32 * j, src + 4 * j, 4);
          for (int b = 0; b < 4; ++b) sum += q[32 * j + b];
        }
        panel.wsum128[lane] = sum * 128;
      }
    }
    return true;
  };
  return norm("ln1.weight", block.ln1_w) && norm("ln1.bias", block.ln1_b) &&
         norm("ln2.weight", block.ln2_w) && norm("ln2.bias", block.ln2_b) &&
         matrix("qkv.weight", qkv, dim, block.qkv) &&
         matrix("proj.weight", dim, dim, block.proj) &&
         matrix("fc1.weight", ffn, dim, block.fc1) &&
         matrix("fc2.weight", dim, ffn, block.fc2);
}
