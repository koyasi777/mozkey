# Copyright 2026 Mozkey contributors
# SPDX-License-Identifier: BSD-3-Clause

"""Target settings for an exported, pinned mitsume-ggml tree."""

import os
from pathlib import Path
import shutil
import subprocess

WIN_X64 = "x86_64-pc-windows-msvc"
WIN_ARM = "aarch64-pc-windows-msvc"
MAC_ARM = "aarch64-apple-darwin"
MAC_INTEL = "x86_64-apple-darwin"
LINUX = ("x86_64-unknown-linux-gnu", "aarch64-unknown-linux-gnu")
TARGETS = (WIN_X64, WIN_ARM, MAC_ARM, MAC_INTEL, *LINUX)


def select(host, target):
    if ("-windows-" in host or host.endswith("-apple-darwin")) and host not in TARGETS:
        raise ValueError(f"Unsupported Rust host for Mitsume: {host}")
    if target is None or target == host:
        return host
    if (host, target) not in ((WIN_X64, WIN_ARM), (MAC_ARM, MAC_INTEL)):
        raise ValueError(f"Unsupported Mitsume cross build: {host} -> {target}")
    return target


def replace_once(path, *changes):
    text = path.read_text(encoding="utf-8")
    for old, new in changes:
        if text.count(old) != 1:
            raise ValueError(f"Review the pinned worker adapter for {path.name}")
        text = text.replace(old, new)
    path.write_text(text, encoding="utf-8", newline="\n")


def macos_arm64(src):
    # Keep ggml's CPU backend independent of the build host. KleidiAI
    # kernels remain separate, including the runtime-selected SME2 path.
    replace_once(src / "crates/mitsume-ggml/cpp/CMakeLists.txt", (
        'set(GGML_NATIVE ON CACHE BOOL "" FORCE)',
        'set(GGML_NATIVE OFF CACHE BOOL "" FORCE)\n'
        'set(GGML_CPU_ARM_ARCH "armv8.2-a+fp16+dotprod" CACHE STRING "" FORCE)\n'
        'set(GGML_CPU_REPACK ON CACHE BOOL "" FORCE)',
    ))


def macos_blas(src):
    # Use the Accelerate ABI available on macOS 12. Defining a macro to
    # zero still selects the new ABI in headers which check #ifdef.
    flag = "#ifndef ACCELERATE_NEW_LAPACK\n#define ACCELERATE_NEW_LAPACK\n#endif\n"
    for name in ("cpu_kernels.hpp", "ggml_common.hpp"):
        replace_once(src / "crates/mitsume-ggml/cpp" / name, (flag, ""))
    ggml = src / "third_party/ggml/src"
    for folder, prefix in (
        ("ggml-blas", "        add_compile_definitions("),
        ("ggml-cpu", "            target_compile_definitions(${GGML_CPU_NAME} PRIVATE "),
    ):
        replace_once(ggml / folder / "CMakeLists.txt",
                     (prefix + "ACCELERATE_NEW_LAPACK)\n", ""),
                     (prefix + "ACCELERATE_LAPACK_ILP64)\n", ""))


def arm64_msvc(env, host, tools, flags):
    # Use the active Developer Prompt's SDK and VC installation. Only the
    # CMake subprocess and target rustc invocations use the ARM64 paths.
    native = "arm64" if host == WIN_ARM else "x64"
    if env.get("VSCMD_ARG_TGT_ARCH", "").lower() != native:
        raise ValueError(f"Use a native {native} Visual Studio Developer Prompt")
    vc = Path(env["VCTOOLSINSTALLDIR"])
    sdk = Path(env["WINDOWSSDKDIR"])
    version = env["WINDOWSSDKVERSION"].strip("\\/")
    binaries = vc / "bin" / ("Host" + native) / "arm64"
    libs = [vc / "lib/arm64", sdk / "Lib" / version / "ucrt/arm64",
            sdk / "Lib" / version / "um/arm64"]
    for directory, name in zip(libs, ("vcruntime.lib", "ucrt.lib", "kernel32.lib")):
        if not (directory / name).is_file():
            raise ValueError(f"Missing ARM64 library: {directory / name}")
    clang = Path(env["VSINSTALLDIR"]) / "VC/Tools/Llvm" / native / "bin/clang-cl.exe"
    if not clang.is_file():
        clang = shutil.which("clang-cl.exe", path=env["PATH"])
    linker = binaries / "link.exe"
    if not clang or not linker.is_file() or not (binaries / "lib.exe").is_file():
        raise ValueError("ARM64 MSVC tools and clang-cl required")
    tools.update(CMAKE_SYSTEM_NAME="Windows", CMAKE_SYSTEM_PROCESSOR="ARM64",
                 CMAKE_LINKER=linker, CMAKE_AR=binaries / "lib.exe")
    for name, key in (("rc", "CMAKE_RC_COMPILER"), ("mt", "CMAKE_MT")):
        tool = sdk / "bin" / version / native / (name + ".exe")
        if tool.is_file():
            tools[key] = tool
    for lang in ("C", "CXX"):
        tools[f"CMAKE_{lang}_COMPILER"] = clang
        tools[f"CMAKE_{lang}_COMPILER_TARGET"] = WIN_ARM
        # Do not require unrelated desktop import libraries for CMake probes.
        tools[f"CMAKE_{lang}_STANDARD_LIBRARIES"] = "kernel32.lib"
    env["CARGO_TARGET_AARCH64_PC_WINDOWS_MSVC_LINKER"] = str(linker)
    flags.extend("-Lnative=" + str(path) for path in libs)
    flags.append("-Clink-arg=/MACHINE:ARM64")
    return dict(env, LIB=os.pathsep.join(map(str, libs)),
                PATH=str(binaries) + os.pathsep + env["PATH"])


def linux_cpu_budget(cpp):
    """Cap each private CPU pool by the worker's inherited affinity."""
    # The portable bridge and the auxiliary kernels have separate pools.
    # Cap both and the one-time weight conversion, keeping the original
    # heuristics as ceilings. Do not forward host environment variables.
    replace_once(cpp / "cpu_kernels.hpp",
                 ("#include <thread>", "#include <thread>\n#include <sched.h>"),
                 ("inline int pool_default_threads() {", """
// Modified by Mozkey contributors. The worker inherits its CPU mask at spawn.
inline int cpu_budget() {
    static const int count = [] {
        cpu_set_t cpus;
        CPU_ZERO(&cpus);
        if (sched_getaffinity(0, sizeof(cpus), &cpus) != 0) return 1;
        return std::max(1, CPU_COUNT(&cpus));
    }();
    return count;
}

inline int pool_default_threads() {"""),
                 ("return std::min(req, 32);", "return std::min({req, 32, cpu_budget()});"),
                 ("return std::min(std::max(hw / 2, 2), 8);",
                  "return std::min({std::max(hw / 2, 2), 8, cpu_budget()});"))
    replace_once(cpp / "ggml_common.hpp",
                 ("const int nt = default_threads(n_threads);",
                  "const int nt = std::min(default_threads(n_threads), mitsume_cpu::cpu_budget());"),
                 ("std::min((int)std::thread::hardware_concurrency(), 8)",
                  "std::min(mitsume_cpu::cpu_budget(), 8)"))


def linux_direct_work(cpp):
    """Allow the dispatcher to finish chunks still waiting for a worker."""
    replace_once(
        cpp / "cpu_kernels.hpp",
        ('struct FastThreadPool {', """#include "direct_work.h"

struct FastThreadPool {"""),
        ('    std::atomic<int> remaining{0};', '    MozkeyRanges ranges;'),
        ("""    void (*fn_ptr)(void *, int32_t, int32_t) = nullptr;
    void * fn_ctx = nullptr;
    int32_t total_n = 0;
    int32_t active_chunks = 0;

""", ''),
        ("""            const int32_t chunks = active_chunks;
            if (tid < chunks) {
                const int32_t n = total_n;
                const int32_t per = (n + chunks - 1) / chunks;
                const int32_t i0 = tid * per;
                const int32_t i1 = std::min(n, i0 + per);
                if (i0 < i1) {
                    fn_ptr(fn_ctx, i0, i1);
                }
            }
            remaining.fetch_sub(1, std::memory_order_release);
""", """            ranges.Help();
"""),
        ("""        fn_ptr = fn;
        fn_ctx = ctx;
        total_n = n;
        active_chunks = chunks;
        remaining.store(n_threads - 1, std::memory_order_release);
""", """        ranges.Publish(n, chunks, fn, ctx);
"""),
        ("""        // Main thread executes chunk 0
        const int32_t per = (n + chunks - 1) / chunks;
        const int32_t i1 = std::min(n, per);
        if (i1 > 0) fn(ctx, 0, i1);

        while (remaining.load(std::memory_order_acquire) > 0) {
            cpu_relax();
        }
""", """        ranges.Lead();
        while (!ranges.Done()) cpu_relax();
        ranges.Retire();
"""),
    )
    shutil.copyfile(Path(__file__).with_name("direct_work.h"), cpp / "direct_work.h")


def linux_f16_tiles(cpp):
    """Pack complete weight tiles using the same runtime ISA as inference."""
    replace_once(cpp / "cpu_kernels.hpp", (
        "struct PackedF16Mat {",
        """// Modified by Mozkey contributors. Convert contiguous groups of eight
// before transposing to [tile, K, 16]. Only the complete tiles use SIMD.
// The scalar converter has its own subnormal rounding and NaN handling.
#if defined(__x86_64__)
#include "direct_tile.h"
MITSUME_TARGET_AVX2_F16C inline void pack_mozkey_tile(
        const float *src, int32_t stride, uint16_t *dst) {
    for (int32_t k = 0; k < stride; k += 8) {
        for (int half = 0; half < 16; half += 8) {
            __m128i rows[8];
            for (int r = 0; r < 8; ++r) {
                const float *row = src + (size_t)(half + r) * stride + k;
                const __m256 x = _mm256_loadu_ps(row);
                // Positive binary32 encodings of 2^-14 and 65504 delimit the
                // normal binary16 range. Keep zero, overflow and NaNs scalar.
                const __m256i magnitude = _mm256_and_si256(
                    _mm256_castps_si256(x), _mm256_set1_epi32(0x7fffffff));
                const __m256i special = _mm256_or_si256(
                    _mm256_cmpgt_epi32(_mm256_set1_epi32(0x38800000), magnitude),
                    _mm256_cmpgt_epi32(magnitude, _mm256_set1_epi32(0x477fe000)));
                if (_mm256_movemask_epi8(special)) {
                    alignas(16) uint16_t scalar[8];
                    for (int j = 0; j < 8; ++j)
                        scalar[j] = f32_to_ieee_f16_scalar(row[j]);
                    rows[r] = _mm_load_si128(reinterpret_cast<const __m128i *>(scalar));
                } else {
                    rows[r] = _mm256_cvtps_ph(x, _MM_FROUND_TO_NEAREST_INT);
                }
            }
            store_mozkey_f16_tile(rows, dst + (size_t)k * 16 + half);
        }
    }
}
#endif

struct PackedF16Mat {"""), (
        """        std::memset(panels.data(), 0, panels.size() * sizeof(uint16_t));
        for (int32_t t = 0; t < n_tiles; ++t) {""",
        """        int32_t first_scalar = 0;
#if defined(__x86_64__)
        if (K > 0 && K % 8 == 0 && cpu_features().avx2_fma && cpu_features().f16c) {
            first_scalar = N / 16;
            // Independent complete tiles only. Reuse the bounded inference
            // pool, then finish any masked tail on the calling thread.
            auto * dst = panels.data();
            parallel_for_range(first_scalar, 128, [&](int32_t begin, int32_t end) {
                for (int32_t t = begin; t < end; ++t) {
                    const size_t offset = (size_t)t * K * 16;
                    pack_mozkey_tile(w_nxk + offset, K, dst + offset);
                }
            }, 64);
        }
#endif
        if (first_scalar == n_tiles) return;
        const size_t start = (size_t)first_scalar * K * 16;
        std::memset(panels.data() + start, 0, (panels.size() - start) * sizeof(uint16_t));
        for (int32_t t = first_scalar; t < n_tiles; ++t) {"""))
    shutil.copyfile(Path(__file__).with_name("direct_tile.h"), cpp / "direct_tile.h")


def linux_dense_f16(cpp):
    """Pack dense Nano matrices once per attention group and once per FFN."""
    header = "/// Direct CPU CharLM executor:"
    load = "            if (!load_charlm_layer_f32(tmap, l, D, qkv_out, F_default,"
    replace_once(cpp / "direct_charlm_sme2.hpp",
                 ("struct DirectLMBlock {", """struct DirectLMBlock {
    // Modified by Mozkey contributors. Index, never a pointer into a vector.
    // -1 denotes the original per-layer path (including Medium).
    int mozkey_attention_owner = -1;"""),
                 ("        blocks.resize(L);", """        blocks.resize(L);
        for (auto & block : blocks) block.mozkey_attention_owner = -1;"""),
                 ("            const auto & blk = blocks[l];", """            const auto & blk = blocks[l];
            const auto & attention = blk.mozkey_attention_owner < 0
                ? blk : blocks[blk.mozkey_attention_owner];"""),
                 ("blk.qkv.matmul(", "attention.qkv.matmul("),
                 ("blk.proj.matmul(", "attention.proj.matmul("),
                 (header, '#include "direct_f16.h"\n\n' + header),
                 (load, """            // Modified by Mozkey contributors. Avoid temporary F32 matrices.
            if (cfg.quant_mode == MG_QUANT_F16 && use_rmsnorm && is_swiglu &&
                !use_sme2 && mitsume_cpu::cpu_features().avx2_fma &&
                mitsume_cpu::cpu_features().f16c &&
                LoadMozkeyDenseF16(tmap, cfg, l, qkv_out, blocks)) {
                max_ffn = std::max(max_ffn, blk.ffn_dim);
                continue;
            }
""" + load))
    shutil.copyfile(Path(__file__).with_name("direct_f16.h"), cpp / "direct_f16.h")


def linux_mapped_embedding(crate):
    """Borrow the checked Nano F32 mapping. Reuse the Medium output head."""
    # The bridge is private to the exported worker. Make the lifetime
    # contract explicit on both sides of the FFI. All other callers and
    # models continue to materialize their own data.
    cpp = crate / "cpp"
    replace_once(crate / "src/config.rs",
                 ("    pub mmap: Mmap,", "    pub mmap: std::sync::Arc<Mmap>,"),
                 ("Ok(Self { mmap, data_offset, entries })",
                  "Ok(Self { mmap: std::sync::Arc::new(mmap), data_offset, entries })"))
    replace_once(crate / "src/lib.rs", (
        "    ffn_map: [i32; 64],",
        "    ffn_map: [i32; 64],\n    borrow_embedding: i32,"), (
        "    raw: *mut MgCharLM,",
        """    raw: *mut MgCharLM,
    // Modified by Mozkey contributors. Drop destroys the native
    // executor before Rust releases the owner's final mapping reference.
    _embedding_owner: Option<std::sync::Arc<memmap2::Mmap>>,"""), (
        "        let c_cfg = MgCharLMConfig {",
        """        let embedding_owner = (prefix == "lm.shared." &&
            st.entries.get("lm.shared.emb.weight").is_some_and(|v| v.dtype == 0))
            .then(|| std::sync::Arc::clone(&st.mmap));
        let c_cfg = MgCharLMConfig {
            borrow_embedding: i32::from(embedding_owner.is_some()),"""), (
        "            max_context: cfg.max_context as usize,\n            rev_max_context:",
        "            _embedding_owner: embedding_owner,\n"
        "            max_context: cfg.max_context as usize,\n            rev_max_context:"))
    replace_once(cpp / "mitsume_ggml.h", (
        "    int32_t ffn_map[64];",
        """    int32_t ffn_map[64];
    // Modified by Mozkey contributors. Set only if emb.weight is kept
    // mapped and read-only through mg_charlm_destroy().
    int32_t borrow_embedding;"""))
    replace_once(cpp / "direct_charlm_sme2.hpp", (
        "    std::vector<float> emb_f32;",
        """    const float* embedding = nullptr;
    std::vector<float> emb_f32;
    MozkeyMediumEmbedding emb_f16;"""), (
        "        if (!load_charlm_emb_f32(tmap, D, emb_f32, emb_rows, emb_dim, err)) return false;",
        """        // Modified by Mozkey contributors. The packed output head
        // still uses the original converter. Avoid copying the full F32
        // input embedding just to read selected token rows.
        if (cfg.borrow_embedding) {
            const auto* v = get_req("emb.weight");
            if (!v || !v->data || v->dtype != 0 || v->ndim != 2 ||
                cfg.vocab_size <= 0 || D <= 0 ||
                v->shape[0] != cfg.vocab_size || v->shape[1] != D ||
                v->nbytes != sizeof(float) * cfg.vocab_size * D ||
                reinterpret_cast<uintptr_t>(v->data) % alignof(float)) {
                err = "invalid mapped Nano embedding";
                return false;
            }
            emb_rows = cfg.vocab_size;
            emb_dim = D;
            embedding = static_cast<const float*>(v->data);
        } else if (use_int8 && mitsume_cpu::cpu_features().avx2_fma &&
                   mitsume_cpu::cpu_features().f16c) {
            const auto* v = get_req("emb.weight");
            if (!v || cfg.vocab_size != cfg.output_vocab_size ||
                !LoadMozkeyMediumEmbedding(*v, cfg.output_vocab_size, D, emb_f16, emb_head)) {
                err = "invalid packed Medium embedding";
                return false;
            }
            emb_rows = static_cast<int32_t>(v->shape[0]);
            emb_dim = D;
        } else {
            if (!load_charlm_emb_f32(tmap, D, emb_f32, emb_rows, emb_dim, err)) return false;
            embedding = emb_f32.data();
        }"""), (
        "        emb_head.pack_nxk_f32(emb_f32.data(),",
        "        if (emb_f16.row.empty()) emb_head.pack_nxk_f32(embedding,"), (
        "                std::memcpy(x_buf.data() + (size_t)t * D, emb_f32.data() + (size_t)tid * D, (size_t)D * sizeof(float));",
        """                float* dst = x_buf.data() + (size_t)t * D;
                if (!emb_f16.row.empty()) {
                    ggml_fp16_to_fp32_row(emb_f16.Lookup(emb_head, tid), dst, D);
                } else {
                    std::memcpy(dst, embedding + (size_t)tid * D, (size_t)D * sizeof(float));
                }"""), (
        "emb_f32.data() + (size_t)tid * emb_dim,", "embedding + (size_t)tid * emb_dim,"))


def linux_embeddings(cpp):
    """Adapt just the private, revision-pinned CPU bridge."""
    # Both lookups use the tied embedding. Share its read-only ggml tensor
    # when the projection would have exactly the same layout and allocation.
    replace_once(cpp / "ggml_charlm.cpp", (
        "    uploads.emplace_back(lm->emb_f16, emb_f32);",
        """    // Modified by Mozkey contributors. Share tied CPU weights.
    const bool tied = lm->runner.is_cpu && q_head == GGML_TYPE_F16 &&
                      !(repack_buft && can_cpu_repack(q_head, lm->emb_rows));
    if (tied) {
        uploads.emplace_back(lm->emb_f16, std::move(emb_f32));
    } else {
        uploads.emplace_back(lm->emb_f16, emb_f32);
    }"""), (
        """    lm->emb_head = new_2d_matmul_w(q_head, E, lm->emb_rows);
    uploads.emplace_back(lm->emb_head, std::move(emb_f32));""",
        """    if (tied) {
        lm->emb_head = lm->emb_f16;
    } else {
        lm->emb_head = new_2d_matmul_w(q_head, E, lm->emb_rows);
        uploads.emplace_back(lm->emb_head, std::move(emb_f32));
    }"""))
    # Nano expands a low-rank tail once, before the worker can accept input.
    # Transpose the small projection once. Accumulate in the original order
    # along k, so the compiler can vectorize independent output columns.
    replace_once(cpp / "ggml_common.hpp", (
        "    // tail_full[r, d] = sum_k t_f[r, k] * p_f[d, k]",
        """    // Modified by Mozkey contributors. Project contiguous rows.
    std::vector<float> proj(p_f.size());
    for (int32_t k = 0; k < td; ++k) {
        for (int32_t d = 0; d < D; ++d) {
            proj[(size_t)k * D + d] = p_f[(size_t)d * td + k];
        }
    }"""), (
        """        for (int32_t d = 0; d < D; ++d) {
            const float * prow = p_f.data() + (size_t)d * (size_t)td;
            float acc = 0.0f;
            for (int32_t k = 0; k < td; ++k) acc += trow[k] * prow[k];
            out[d] = acc;
        }""",
        """        std::fill_n(out, D, 0.0f);
        for (int32_t k = 0; k < td; ++k) {
            const float * row = proj.data() + (size_t)k * D;
            for (int32_t d = 0; d < D; ++d) out[d] += trow[k] * row[d];
        }"""))


def build_bridge(root, host, target, env, flags):
    # Build in a short directory, independent of Cargo's OUT_DIR layout.
    # Preserve the link directives of the pinned build.rs.
    crate = root / "src/crates/mitsume-ggml"
    cpp = crate / "cpp"
    if target in LINUX:
        linux_embeddings(cpp)
        linux_cpu_budget(cpp)
        linux_direct_work(cpp)
        if target == "x86_64-unknown-linux-gnu":
            linux_f16_tiles(cpp)
            linux_dense_f16(cpp)
            linux_mapped_embedding(crate)
        # GCC/Clang expand __FILE__ in ggml even for release builds. Use
        # one CMake argument, without interpolating host paths into code.
        project = "project(mitsume_ggml_bridge C CXX)"
        replace_once(cpp / "CMakeLists.txt", (project, project + """
get_filename_component(mozkey_export "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)
add_compile_options("-ffile-prefix-map=${mozkey_export}=/mozkey/mitsume")"""))
    base = root / "bridge"
    replace_once(cpp / "CMakeLists.txt", *(
        (f'set(GGML_{key} ON CACHE BOOL "" FORCE)',
         f'set(GGML_{key} OFF CACHE BOOL "" FORCE)')
        for key in ("NATIVE", "CPU_KLEIDIAI")))
    tools = {"CMAKE_TRY_COMPILE_CONFIGURATION": "Release"}
    options = dict(CMAKE_BUILD_TYPE="Release", CMAKE_EXPORT_COMPILE_COMMANDS="ON",
                   FETCHCONTENT_FULLY_DISCONNECTED="ON", GGML_CPU_REPACK="ON")
    # Turning off GGML_NATIVE alone can enable extra ISA flags on native Intel.
    disabled = ("NATIVE CPU_KLEIDIAI CPU_ALL_VARIANTS CCACHE OPENMP METAL CUDA VULKAN "
                "BACKEND_DL SSE42 AVX AVX_VNNI AVX2 BMI2 AVX512 AVX512_VBMI "
                "AVX512_VNNI AVX512_BF16 FMA F16C AMX_TILE AMX_INT8 AMX_BF16")
    options.update(("GGML_" + name, "OFF") for name in disabled.split())
    cmake_env = env
    if target == WIN_ARM:
        cmake_env = arm64_msvc(env, host, tools, flags)
        options.update(GGML_BLAS="OFF", GGML_ACCELERATE="OFF")
    elif target in LINUX:
        # Use baseline ggml and the worker's runtime CPU dispatch. No network
        # downloads, host-native ISA flags or optional accelerator libraries.
        options.update(GGML_BLAS="OFF", GGML_ACCELERATE="OFF")
    elif target == MAC_INTEL:
        sdk = subprocess.check_output(
            ["xcrun", "--sdk", "macosx", "--show-sdk-path"], text=True, env=env).strip()
        tools.update(CMAKE_SYSTEM_NAME="Darwin", CMAKE_SYSTEM_PROCESSOR="x86_64",
                     CMAKE_OSX_ARCHITECTURES="x86_64", CMAKE_OSX_SYSROOT=sdk,
                     CMAKE_OSX_DEPLOYMENT_TARGET="12.0", CMAKE_C_COMPILER="/usr/bin/clang",
                     CMAKE_CXX_COMPILER="/usr/bin/clang++")
        options.update(GGML_BLAS="ON", GGML_BLAS_VENDOR="Apple", GGML_ACCELERATE="ON")
        env.update(SDKROOT=sdk, CARGO_TARGET_X86_64_APPLE_DARWIN_LINKER="/usr/bin/clang")
    else:
        raise ValueError(f"Unexpected portable target: {target}")
    # Compiler detection runs in nested try_compile projects too.
    config = root / "target.cmake"
    with config.open("x", encoding="utf-8", newline="\n") as out:
        for key, value in tools.items():
            value = str(value).replace("\\", "/")
            if any(c in value for c in '\n\r";$'):
                raise ValueError(f"Invalid CMake value for {key}")
            cache = ' CACHE STRING ""' if key.endswith("_STANDARD_LIBRARIES") else ""
            if key.startswith("CMAKE_OSX_"):
                cache = ' CACHE STRING "" FORCE'
            print(f'set({key} "{value}"{cache})', file=out)
    options["CMAKE_TOOLCHAIN_FILE"] = config.as_posix()
    generator = "Ninja" if target == WIN_ARM or shutil.which("ninja") else "Unix Makefiles"
    subprocess.run(["cmake", "-S", cpp, "-B", base, "-G", generator,
                    *(f"-D{k}={v}" for k, v in options.items())], env=cmake_env, check=True)
    subprocess.run(["cmake", "--build", base, "--target", "mitsume_ggml_bridge",
                    "--parallel", env.get("CMAKE_BUILD_PARALLEL_LEVEL") or str(os.cpu_count() or 1)],
                   env=cmake_env, check=True)
    script = crate / "build.rs"
    text = script.read_text(encoding="utf-8")
    start = '    let mut cfg = Command::new("cmake");'
    end = '    // Search paths for static libs'
    if text.count(start) != 1 or text.count(end) != 1 or text.index(start) >= text.index(end):
        raise ValueError("Review upstream CMake invocation")
    replace_once(script, ("use std::process::Command;\n", ""),
                 ('    let out_dir = PathBuf::from(env::var("OUT_DIR").unwrap());\n', ""),
                 ('    let build_dir = out_dir.join("cmake_build");',
                  '    // Modified by Mozkey contributors. Reuse the target CPU bridge.\n'
                  '    let build_dir = PathBuf::from(env::var_os("MOZKEY_BRIDGE").unwrap());'),
                 (text[text.index(start):text.index(end)], ""))
    env["MOZKEY_BRIDGE"] = str(base)
