// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause
//
// Included once inside mitsume_ggml, after DirectLMBlock. Rust has already
// matched the entire header, config, vocabulary and length to the pinned
// Medium bundle. Only backend-specific layouts are built here.

struct MozkeyQ8Matrix {
  const uint8_t* peaks = nullptr;
  const int8_t* values = nullptr;
  size_t groups = 0;

  bool Open(const MgTensorView& v, int n, int k) {
    if (!v.data || n <= 0 || k <= 0 || n % 16 || k % 64 ||
        v.dtype != 2 || v.ndim != 2 || v.shape[0] != n ||
        v.shape[1] != int64_t{k / 64} * 66 ||
        static_cast<size_t>(n) > SIZE_MAX / (k / 64) / 256) return false;
    groups = static_cast<size_t>(n) * (k / 64);
    if (v.nbytes != groups * 66) return false;
    peaks = static_cast<const uint8_t*>(v.data);
    values = reinterpret_cast<const int8_t*>(peaks + 2 * groups);
    return true;
  }

  bool Scale(size_t i, float& step) const {
    ggml_fp16_t half;
    std::memcpy(&half, peaks + 2 * i, 2);
    // Reject negative nonzero, NaN and infinity even under fast-math.
    if (half >= 0x7c00 && half != 0x8000) return false;
    step = half == 0x8000 ? 0.0f : ggml_fp16_to_fp32(half) / 127.0f;
    return true;
  }

  // SME2 consumes BF16 through the original upstream packer. Only one
  // matrix is reconstructed at a time. This cannot restore discarded bits.
  bool Expand(std::vector<float>& out) const {
    out.resize(groups * 64);
    for (size_t i = 0; i < groups; ++i) {
      float step;
      if (!Scale(i, step)) return false;
      for (size_t j = i * 64; j < (i + 1) * 64; ++j) {
        out[j] = values[j] * step;
      }
    }
    return true;
  }
};

#if defined(__linux__) && defined(__x86_64__)
// Each panel holds 16 rows of 64 signed bytes. Transpose 4 rows of
// 4-byte groups at a time so writes stay local to the current panel.
inline bool PackMozkeyQ8Panel(const MozkeyQ8Matrix& src, size_t first,
                               size_t stride, mitsume_cpu::Int8Panel16x64& panel) {
  for (int lane = 0; lane < 16; lane += 4) {
    __m128i sums[4]{};
    for (int r = 0; r < 4; ++r) {
      if (!src.Scale(first + (lane + r) * stride, panel.d[lane + r])) return false;
    }
    auto* half = (lane < 8 ? panel.q_lo : panel.q_hi) + (lane % 8) * 4;
    for (int col = 0; col < 64; col += 16) {
      auto* out = half + 8 * col;
      __m128i rows[4];
      for (int r = 0; r < 4; ++r) {
        const size_t i = first + (lane + r) * stride;
        rows[r] = _mm_loadu_si128(
            reinterpret_cast<const __m128i*>(src.values + 64 * i + col));
        // SSE2 sums unsigned bytes in two lanes. Bias by 128, then
        // subtract the exact bias of a complete row before scaling.
        const __m128i biased = _mm_xor_si128(rows[r], _mm_set1_epi8(-128));
        sums[r] = _mm_add_epi64(sums[r], _mm_sad_epu8(biased, _mm_setzero_si128()));
      }
      const __m128i a = _mm_unpacklo_epi32(rows[0], rows[1]);
      const __m128i b = _mm_unpacklo_epi32(rows[2], rows[3]);
      const __m128i c = _mm_unpackhi_epi32(rows[0], rows[1]);
      const __m128i d = _mm_unpackhi_epi32(rows[2], rows[3]);
      _mm_storeu_si128(reinterpret_cast<__m128i*>(out + 0), _mm_unpacklo_epi64(a, b));
      _mm_storeu_si128(reinterpret_cast<__m128i*>(out + 32), _mm_unpackhi_epi64(a, b));
      _mm_storeu_si128(reinterpret_cast<__m128i*>(out + 64), _mm_unpacklo_epi64(c, d));
      _mm_storeu_si128(reinterpret_cast<__m128i*>(out + 96), _mm_unpackhi_epi64(c, d));
    }
    for (int r = 0; r < 4; ++r) {
      const __m128i sum = _mm_add_epi64(sums[r], _mm_srli_si128(sums[r], 8));
      panel.wsum128[lane + r] = (_mm_cvtsi128_si32(sum) - 64 * 128) * 128;
    }
  }
  return true;
}
#endif

inline bool LoadMozkeyNorms(const TensorMap& tensors, int layer, int dim,
                            std::vector<float>& w1, std::vector<float>& b1,
                            std::vector<float>& w2, std::vector<float>& b2) {
  const std::string prefix = "blocks." + std::to_string(layer) + ".";
  const auto norm = [&](const char* name, std::vector<float>& dst) {
    const auto it = tensors.find(prefix + name);
    if (it == tensors.end()) return false;
    const auto& v = it->second;
    if (!v.data || v.dtype != 1 || v.ndim != 1 || v.shape[0] != dim ||
        v.nbytes != static_cast<size_t>(dim) * 2) return false;
    dst = view_to_f32(v);
    return true;
  };
  return norm("ln1.weight", w1) && norm("ln1.bias", b1) &&
         norm("ln2.weight", w2) && norm("ln2.bias", b2);
}

// One synchronous batch per Medium direction. The caller fixes the block
// vector's size before collecting views. Allocate and validate on the caller,
// then fill disjoint panels while the read-only tensor mapping is still live.
// No input, allocations, model views or work escape the load operation.
struct MozkeyQ8Batch {
#if defined(__linux__) && defined(__x86_64__)
  struct Matrix {
    MozkeyQ8Matrix source;
    mitsume_cpu::PackedInt8Mat* destination;
  };
  std::vector<Matrix> matrices;

  bool Pack() const {
    // Four matrices per layer. Give each chunk at least three layers of
    // work on this 12-layer model. Use the inference pool and its CPU cap.
    constexpr int kChunk = 4 * 3;
    if (matrices.empty() || matrices.size() > INT32_MAX - kChunk) return false;
    std::atomic<bool> valid{true};
    mitsume_cpu::parallel_for_range(
        static_cast<int32_t>(matrices.size()), kChunk, [&](int first, int end) {
          for (int i = first; i < end; ++i) {
            const auto& m = matrices[i];
            auto& dst = *m.destination;
            for (int t = 0; t < dst.n_tiles; ++t) {
              const size_t start = static_cast<size_t>(t) * dst.ng;
              for (int g = 0; g < dst.ng; ++g) {
                if (!PackMozkeyQ8Panel(m.source, start * 16 + g, dst.ng,
                                       dst.panels[start + g])) {
                  valid.store(false, std::memory_order_relaxed);
                  return;
                }
              }
            }
          }
        }, kChunk);
    return valid.load(std::memory_order_relaxed);
  }
#else
  // Other layouts are populated immediately by the original loader.
  bool Pack() const { return true; }
#endif
};

inline bool LoadMozkeyQ8(const TensorMap& tensors, int layer, int dim,
                         int qkv, int ffn, bool sme2, DirectLMBlock& block,
                         MozkeyQ8Batch& batch) {
  const std::string prefix = "blocks." + std::to_string(layer) + ".";
  const auto matrix = [&](const char* name, int n, int k, Sme2PackedWeight& dst) {
    const auto it = tensors.find(prefix + name);
    MozkeyQ8Matrix src;
    if (it == tensors.end() || !src.Open(it->second, n, k)) return false;
    if (sme2) {
#ifdef MITSUME_HAVE_SME2_KAI
      std::vector<float> weights;
      if (!src.Expand(weights)) return false;
      dst.pack_nxk_f32(weights.data(), n, k, true, false);
      return dst.kind == Sme2PackedWeight::Kind::Sme2Bf16;
#else
      return false;
#endif
    }
    dst.kind = Sme2PackedWeight::Kind::Int8Q8;
    auto& mat = dst.int8_mat;
    dst.N = mat.N = n;
    dst.K = mat.K = k;
    mat.ng = k / 64;
    mat.n_tiles = n / 16;
    mat.panels.resize(src.groups / 16);
    if (!mat.panels.data()) return false;
#if defined(__linux__) && defined(__x86_64__)
    batch.matrices.push_back({src, &mat});
#else
    for (int row = 0; row < n; ++row) {
      const int lane = row % 16;
      for (int g = 0; g < mat.ng; ++g) {
        auto& panel = mat.panels[static_cast<size_t>(row / 16) * mat.ng + g];
        const size_t i = static_cast<size_t>(row) * mat.ng + g;
        if (!src.Scale(i, panel.d[lane])) return false;
        const auto* bytes = src.values + i * 64;
        auto* q = (lane < 8 ? panel.q_lo : panel.q_hi) + (lane % 8) * 4;
        int sum = 0;
        for (int j = 0; j < 16; ++j) {
          std::memcpy(q + 32 * j, bytes + 4 * j, 4);
          for (int b = 0; b < 4; ++b) sum += q[32 * j + b];
        }
        panel.wsum128[lane] = sum * 128;
      }
    }
#endif
    return true;
  };
  return LoadMozkeyNorms(tensors, layer, dim, block.ln1_w, block.ln1_b,
                          block.ln2_w, block.ln2_b) &&
         matrix("qkv.weight", qkv, dim, block.qkv) &&
         matrix("proj.weight", dim, dim, block.proj) &&
         matrix("fc1.weight", ffn, dim, block.fc1) &&
         matrix("fc2.weight", dim, ffn, block.fc2);
}

// ggml Q8_0 uses 32 values per block. The two halves of each stored B64
// group share the same rounded scale. Leave hardware repacking to ggml.
inline bool UploadMozkeyQ8(const TensorMap& tensors, int layer, const char* name,
                           ggml_tensor* dst) {
  struct Block {
    ggml_fp16_t scale;
    int8_t values[32];
  };
  static_assert(sizeof(Block) == 34 && offsetof(Block, values) == 2);
  const auto it = tensors.find("blocks." + std::to_string(layer) + "." + name);
  if (it == tensors.end() || !dst || dst->type != GGML_TYPE_Q8_0 ||
      ggml_blck_size(dst->type) != 32 || ggml_type_size(dst->type) != sizeof(Block) ||
      dst->ne[0] <= 0 || dst->ne[0] > INT32_MAX || dst->ne[1] <= 0 ||
      dst->ne[1] > INT32_MAX || dst->ne[2] != 1 || dst->ne[3] != 1) return false;
  MozkeyQ8Matrix src;
  if (!src.Open(it->second, static_cast<int>(dst->ne[1]),
                static_cast<int>(dst->ne[0]))) return false;
  const size_t bytes = 2 * src.groups * sizeof(Block);
  if (ggml_nbytes(dst) != bytes) return false;
  std::vector<Block> blocks(2 * src.groups);
  for (size_t i = 0; i < src.groups; ++i) {
    float step;
    if (!src.Scale(i, step)) return false;
    blocks[2 * i].scale = blocks[2 * i + 1].scale = ggml_fp32_to_fp16(step);
    std::memcpy(blocks[2 * i].values, src.values + i * 64, 32);
    std::memcpy(blocks[2 * i + 1].values, src.values + i * 64 + 32, 32);
  }
  ggml_backend_tensor_set(dst, blocks.data(), 0, bytes);
  return true;
}
