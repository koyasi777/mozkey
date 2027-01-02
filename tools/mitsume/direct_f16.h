// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause
//
// Included inside mitsume_ggml after DirectLMBlock, Linux x86-64 only.
// Pinned Nano layers and Medium embeddings use finite F16. A round trip
// through binary32 preserves all their bits, including subnormals and -0.
// Write the same [N/16,K,16] panels directly from the mapped weights.

inline bool PackMozkeyF16(Sme2PackedWeight& dst, int n, int k,
                          const void* first, const void* second = nullptr) {
  if (!first || n <= 0 || k <= 0 || n % 16 || k % 8 ||
      (second && n > INT32_MAX / 2)) return false;
  auto& mat = dst.f16_mat;
  dst.kind = Sme2PackedWeight::Kind::PackedF16;
  dst.N = mat.N = second ? 2 * n : n;
  dst.K = mat.K = k;
  mat.n_tiles = mat.N / 16;
  mat.panels.resize(static_cast<size_t>(dst.N) * dst.K);
  // SwiGLU appends the up projection to the gate on a tile boundary.
  uint16_t* out = mat.panels.data();
  if (!out) return false;
  // Each range owns whole tiles and uses absolute offsets, even for
  // a range crossing the gate/up seam. No shared mutable write cursor.
  const int tiles = n / 16;
  mitsume_cpu::parallel_for_range(mat.n_tiles, 128, [&](int begin, int end) {
    for (int t = begin; t < end; ++t) {
      const bool upper = t >= tiles;
      const auto* src = static_cast<const uint8_t*>(upper ? second : first) +
                        size_t{32} * (upper ? t - tiles : t) * k;
      uint16_t* dst_tile = out + size_t{16} * t * k;
      for (int col = 0; col < k; col += 8) {
        for (int half = 0; half < 16; half += 8) {
          __m128i rows[8];
          for (int r = 0; r < 8; ++r) {
            const size_t offset = static_cast<size_t>(half + r) * k + col;
            rows[r] = _mm_loadu_si128(
                reinterpret_cast<const __m128i*>(src + 2 * offset));
          }
          mitsume_cpu::store_mozkey_f16_tile(rows, dst_tile + half);
        }
        dst_tile += 8 * 16;
      }
    }
  }, 64);
  return true;
}

// The packed output head already owns all shared rows, in [N/16,K,16]
// order. Retain only the extra input tokens and one row of scratch, never a
// pointer into the model mapping. Padding lanes are not input tokens.
struct MozkeyMediumEmbedding {
  std::vector<ggml_fp16_t> tail;
  std::vector<ggml_fp16_t> row;

  // Called in the executor's serial lookup loop, with the same clamped id
  // as the dense path. The consumer converts the row before the next call.
  const ggml_fp16_t* Lookup(const Sme2PackedWeight& head, size_t token) {
    const size_t dim = row.size();
    if (token >= head.N) return tail.data() + (token - head.N) * dim;
    const auto* tile = head.f16_mat.panels.data() + (token / 16) * 16 * dim;
    for (size_t c = 0; c < dim; ++c) row[c] = tile[16 * c + token % 16];
    return row.data();
  }
};

inline bool LoadMozkeyMediumEmbedding(const MgTensorView& view, int vocab, int dim,
                                      MozkeyMediumEmbedding& input,
                                      Sme2PackedWeight& head) {
  if (!view.data || view.dtype != 1 || view.ndim != 2 ||
      vocab <= 0 || vocab > INT32_MAX - 15 || dim <= 0 || dim % 8 ||
      view.shape[1] != dim || view.shape[0] > INT32_MAX) return false;
  const int padded = (vocab + 15) / 16 * 16;
  if (view.shape[0] < padded ||
      view.nbytes != sizeof(ggml_fp16_t) * view.shape[0] * dim) return false;
  if (!PackMozkeyF16(head, padded, dim, view.data)) return false;
  input.row.resize(dim);
  input.tail.resize(static_cast<size_t>(view.shape[0] - vocab) * dim);
  if (!input.tail.empty()) {
    const size_t bytes = input.tail.size() * sizeof(ggml_fp16_t);
    const auto* src = static_cast<const uint8_t*>(view.data);
    std::memcpy(input.tail.data(), src + (view.nbytes - bytes), bytes);
  }
  auto& mat = head.f16_mat;
  head.N = mat.N = vocab;
  if (padded != vocab) {
    auto* last = mat.panels.data() + static_cast<size_t>(padded - 16) * dim;
    for (int col = 0; col < dim; ++col, last += 16)
      std::fill_n(last + vocab % 16, padded - vocab, uint16_t{0});
  }
  return true;
}

// Only accept the explicit, decoupled Nano architecture. Let the original
// loader handle implicit maps, LoRA, alternative dtypes and partial tiles.
inline bool LoadMozkeyDenseF16(const TensorMap& tensors, const MgCharLMConfig& cfg,
                               int layer, int qkv,
                               std::vector<DirectLMBlock>& blocks) {
  if (layer < 0 || layer >= 64 || static_cast<size_t>(layer) >= blocks.size() ||
      layer >= cfg.attn_map_len ||
      layer >= cfg.ffn_map_len) return false;
  const std::string norms = "layers." + std::to_string(layer) + ".";
  const std::string attn = "attns." + std::to_string(cfg.attn_map[layer]) + ".";
  const std::string ffn = "ffns." + std::to_string(cfg.ffn_map[layer]) + ".";
  const std::string ln1 = norms + "ln1.weight";
  const std::string ln2 = norms + "ln2.weight";
  for (const auto& entry : tensors) {
    if (entry.first.compare(0, norms.size(), norms) == 0 &&
        entry.first != ln1 && entry.first != ln2) return false;
  }
  const int d = cfg.d_model;
  const auto gate = tensors.find(ffn + "fc_gate.weight");
  if (gate == tensors.end() || gate->second.ndim != 2 ||
      gate->second.shape[0] <= 0 || gate->second.shape[0] > INT32_MAX / 2) return false;
  const int f = static_cast<int>(gate->second.shape[0]);
  if (d <= 0 || qkv <= 0 || d % 16 || qkv % 16 || f % 16) return false;
  const auto get = [&](const std::string& key, int rows, int cols = 0) -> const void* {
    const auto it = tensors.find(key);
    if (it == tensors.end()) return nullptr;
    const auto& v = it->second;
    if (v.dtype != 1 || v.ndim != (cols ? 2 : 1) || v.shape[0] != rows ||
        (cols && v.shape[1] != cols) ||
        v.nbytes != size_t{2} * rows * (cols ? cols : 1)) return nullptr;
    return v.data;
  };
  const void* q = get(attn + "qkv.weight", qkv, d);
  const void* p = get(attn + "proj.weight", d, d);
  const void* g = get(ffn + "fc_gate.weight", f, d);
  const void* u = get(ffn + "fc_up.weight", f, d);
  const void* down = get(ffn + "fc_down.weight", d, f);
  if (!q || !p || !g || !u || !down || !get(ln1, d) || !get(ln2, d)) return false;
  // Only fully validated dense layers may share the exact two attention
  // tensors selected by this model's map. Layer norms, FFN, and all runtime
  // state remain independent. A generic/LoRA layer is never an owner.
  int owner = layer;
  for (int i = 0; i < layer; ++i) {
    if (cfg.attn_map[i] == cfg.attn_map[layer] &&
        blocks[i].mozkey_attention_owner == i) {
      owner = i;
      break;
    }
  }
  auto& block = blocks[layer];
  block.ffn_dim = f;
  block.ln1_w = view_to_f32(tensors.at(ln1));
  block.ln2_w = view_to_f32(tensors.at(ln2));
  if (owner == layer && (!PackMozkeyF16(block.qkv, qkv, d, q) ||
                         !PackMozkeyF16(block.proj, d, d, p))) return false;
  if (!PackMozkeyF16(block.fc1, f, d, g, u) ||
      !PackMozkeyF16(block.fc2, d, f, down)) return false;
  block.mozkey_attention_owner = owner;
  return true;
}
