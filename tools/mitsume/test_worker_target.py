# Copyright 2026 Mozkey contributors
# SPDX-License-Identifier: BSD-3-Clause

"""Build decisions only. No compiler, model download or target execution."""

import hashlib
import os
from pathlib import Path
import tempfile
import unittest
from unittest import mock

import build_worker as mw
import worker_target as wt


class WorkerTargetTest(unittest.TestCase):
    def test_linux_source_paths(self):
        flags = mw.linux_source_paths(self.root / "export 1", {"CARGO_HOME": str(self.root / "cache")})
        self.assertEqual(flags, [
            f"--remap-path-prefix={self.root}/cache=/mozkey/cargo",
            f"--remap-path-prefix={self.root}/export 1=/mozkey/mitsume"])
        for bad in ("home\x1f-Ctarget-cpu=native", "home\x1f"):
            with self.assertRaises(ValueError):
                mw.linux_source_paths(self.root, {"CARGO_HOME": bad})
            with self.assertRaises(ValueError):
                mw.linux_source_paths(self.root / bad, {})

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name).resolve()
        (self.root / "src/third_party/kleidiai/kai").mkdir(parents=True)

    def test_target_pairs(self):
        with self.assertRaises(ValueError):
            wt.select("i686-pc-windows-msvc", None)
        for host in wt.TARGETS:
            self.assertEqual(wt.select(host, None), host)
            self.assertEqual(wt.select(host, host), host)
            for target in wt.TARGETS:
                if host == target:
                    continue
                if (host, target) in ((wt.WIN_X64, wt.WIN_ARM), (wt.MAC_ARM, wt.MAC_INTEL)):
                    self.assertEqual(wt.select(host, target), target)
                else:
                    with self.assertRaises(ValueError):
                        wt.select(host, target)

    def exercise(self, host, target, *, sysroot=None):
        calls = []
        native = {
            "RUSTFLAGS": "-Ctarget-cpu=native",
            "CARGO_TARGET_AARCH64_APPLE_DARWIN_RUSTFLAGS": "-Ctarget-cpu=native",
            "CARGO_TARGET_X86_64_APPLE_DARWIN_RUSTFLAGS": "-Ctarget-cpu=native",
            "CARGO_BUILD_RUSTFLAGS": "-Ctarget-cpu=native",
            "CFLAGS": "-march=native",
            "CXXFLAGS": "-mcpu=native",
            "ARCHFLAGS": "-arch x86_64",
        }

        def record(args, **kw):
            calls.append((args, kw["env"].copy()))

        with mock.patch.object(mw.subprocess, "check_output", return_value="host: " + host), \
                mock.patch.object(mw.subprocess, "run", side_effect=record), \
                mock.patch.object(wt, "build_bridge") as bridge, \
                mock.patch.object(wt, "macos_blas") as blas, \
                mock.patch.object(wt, "macos_arm64") as arm, \
                mock.patch.dict(os.environ, native, CARGO_ENCODED_RUSTFLAGS="-Ctarget-cpu=native"):
            binary = mw.build(self.root, target=target, sysroot=sysroot)
        self.assertEqual(bridge.called, (target or host) in (wt.WIN_ARM, wt.MAC_INTEL, *wt.LINUX))
        self.assertEqual(blas.called, host in (wt.MAC_ARM, wt.MAC_INTEL))
        if (target or host) == wt.MAC_ARM:
            arm.assert_called_once_with(self.root / "src")
        else:
            arm.assert_not_called()
        for args, env in calls[-2:]:
            self.assertIn("--offline", args)
            self.assertIn("--locked", args)
            self.assertNotIn("RUSTFLAGS", env)
            if host in (wt.MAC_ARM, wt.MAC_INTEL):
                self.assertFalse(native.keys() & env.keys())
                expected = "--sysroot=" + str(sysroot.resolve()) if sysroot else ""
                self.assertEqual(env["CARGO_ENCODED_RUSTFLAGS"], expected)
            if host in wt.LINUX:
                self.assertNotIn("CARGO_BUILD_RUSTFLAGS", env)
                self.assertEqual(env["CARGO_ENCODED_RUSTFLAGS"].split("\x1f"),
                                 mw.linux_source_paths(self.root, env))
                self.assertNotIn("CXXFLAGS", env)
            if bridge.called:
                self.assertNotIn("CFLAGS", env)
            self.assertEqual(env["MITSUME_GGML_METAL"], "0")
        return calls[-1][0], binary

    def test_cross_never_runs(self):
        for host, target in ((wt.WIN_X64, wt.WIN_ARM), (wt.MAC_ARM, wt.MAC_INTEL)):
            cmd, exe = self.exercise(host, target)
            self.assertIn("--no-run", cmd)
            self.assertNotIn("--include-ignored", cmd)
            self.assertEqual(cmd[cmd.index("--target") + 1], target)
            self.assertEqual(exe.parent.parent.name, target)

    def test_native_runs(self):
        for host in wt.TARGETS:
            cmd, _ = self.exercise(host, None)
            self.assertNotIn("--no-run", cmd)
            self.assertIn("--include-ignored", cmd)

    def test_intel_cross_preserves_explicit_sysroot(self):
        sdk = self.root / "rust sysroot"
        (sdk / "lib/rustlib" / wt.MAC_INTEL / "lib").mkdir(parents=True)
        cmd, _ = self.exercise(wt.MAC_ARM, wt.MAC_INTEL, sysroot=sdk)
        self.assertIn("--no-run", cmd)

    def test_arm_mac_cpu_baseline(self):
        src = self.root / "src"
        cmake = src / "crates/mitsume-ggml/cpp/CMakeLists.txt"
        cmake.parent.mkdir(parents=True)
        kai = 'set(GGML_CPU_KLEIDIAI ON CACHE BOOL "" FORCE)'
        cmake.write_text('set(GGML_NATIVE ON CACHE BOOL "" FORCE)\n' + kai, encoding="utf-8")
        wt.macos_arm64(src)
        self.assertEqual(cmake.read_text(encoding="utf-8").splitlines(), [
            'set(GGML_NATIVE OFF CACHE BOOL "" FORCE)',
            'set(GGML_CPU_ARM_ARCH "armv8.2-a+fp16+dotprod" CACHE STRING "" FORCE)',
            'set(GGML_CPU_REPACK ON CACHE BOOL "" FORCE)',
            kai,
        ])

    def test_arm_mac_requires_pinned_cmake(self):
        src = self.root / "src"
        cmake = src / "crates/mitsume-ggml/cpp/CMakeLists.txt"
        cmake.parent.mkdir(parents=True)
        anchor = b'set(GGML_NATIVE ON CACHE BOOL "" FORCE)\n'
        for data in (b"", anchor + anchor):
            cmake.write_bytes(data)
            with self.assertRaises(ValueError):
                wt.macos_arm64(src)
            self.assertEqual(cmake.read_bytes(), data)

    def test_arm_mac_requires_local_kleidiai(self):
        (self.root / "src/third_party/kleidiai/kai").rmdir()
        with self.assertRaisesRegex(ValueError, "KleidiAI"):
            self.exercise(wt.MAC_ARM, None)

    def test_reuse_medium(self):
        medium = self.root / "in"
        medium.mkdir()
        (medium / "model.safetensors").write_bytes(b"packed")
        with mock.patch.object(mw, "NANO_FILES", {}), mock.patch.object(mw, "MEDIUM_FILES", {}), \
                mock.patch.object(mw.pack_medium, "PACKED_SHA256", hashlib.sha256(b"packed").hexdigest()), \
                mock.patch.object(mw.pack_medium, "pack") as pack, mock.patch.object(mw, "prepare_source") as prep:
            mw.prepare(None, self.root, self.root, medium, packed=True, prepacked=True)
            pack.assert_not_called()
            prep.assert_called_once_with(None, self.root, packed=True)
            wrong = self.root / "wrong"
            wrong.mkdir()
            (medium / "model.safetensors").write_bytes(b"original")
            with self.assertRaisesRegex(ValueError, "model.safetensors"):
                mw.prepare(None, self.root, wrong, medium, packed=True, prepacked=True)

    def test_linux_f16_pack_is_guarded_and_pinned(self):
        path = self.root / "cpu_kernels.hpp"
        header = self.root / "direct_tile.h"
        decl = "struct PackedF16Mat {"
        loop = ("        std::memset(panels.data(), 0, panels.size() * sizeof(uint16_t));\n"
                "        for (int32_t t = 0; t < n_tiles; ++t) {")
        for old in (decl, decl + decl + loop, loop + loop):
            with self.subTest(anchor=old):
                path.write_text(old)
                with self.assertRaises(ValueError):
                    wt.linux_f16_tiles(self.root)
                self.assertEqual(path.read_text(), old)
                self.assertFalse(header.exists())
        path.write_text(decl + "\n" + loop)
        wt.linux_f16_tiles(self.root)
        new = path.read_text()
        self.assertIn("cpu_features().avx2_fma && cpu_features().f16c", new)
        self.assertIn("MITSUME_TARGET_AVX2_F16C inline", new)
        self.assertIn('#include "direct_tile.h"', new)
        self.assertEqual(header.read_bytes(),
                         Path(wt.__file__).with_name(header.name).read_bytes())
        self.assertIn("store_mozkey_f16_tile(rows,", new)
        self.assertIn("K % 8 == 0", new)
        self.assertIn("f32_to_ieee_f16_scalar", new)
        self.assertIn("t = first_scalar; t < n_tiles;", new)

    def test_linux_dense_f16_requires_the_pinned_layer_loop(self):
        path = self.root / "direct_charlm_sme2.hpp"
        header = self.root / "direct_f16.h"
        doc = "/// Direct CPU CharLM executor:"
        load = "            if (!load_charlm_layer_f32(tmap, l, D, qkv_out, F_default,"
        anchors = (doc, load, "struct DirectLMBlock {", "        blocks.resize(L);",
                   "            const auto & blk = blocks[l];",
                   "blk.qkv.matmul(", "blk.proj.matmul(")
        valid = "\n".join(anchors)
        for anchor in anchors:
            for copies in (0, 2):
                with self.subTest(anchor=anchor, copies=copies):
                    old = valid.replace(anchor, anchor * copies)
                    path.write_text(old)
                    with self.assertRaises(ValueError):
                        wt.linux_dense_f16(self.root)
                    self.assertEqual(path.read_text(), old)
                    self.assertFalse(header.exists())
        path.write_text(valid)
        wt.linux_dense_f16(self.root)
        new = path.read_text()
        self.assertEqual(header.read_bytes(),
                         Path(wt.__file__).with_name(header.name).read_bytes())
        self.assertIn("store_mozkey_f16_tile(rows,", header.read_text())
        self.assertEqual(new.count(load), 1)
        self.assertLess(new.index("LoadMozkeyDenseF16"), new.index(load))
        self.assertIn("blocks[blk.mozkey_attention_owner]", new)
        for weight in ("qkv", "proj"):
            self.assertIn(f"attention.{weight}.matmul(", new)
            self.assertNotIn(f"blk.{weight}.matmul(", new)
        for guard in ("MG_QUANT_F16", "use_rmsnorm", "is_swiglu", "!use_sme2",
                      "cpu_features().avx2_fma", "cpu_features().f16c"):
            self.assertIn(guard, new[:new.index("LoadMozkeyDenseF16")])

    def test_linux_mapped_embedding_requires_owner_and_verified_view(self):
        # Exercise the private Rust/C++ ABI changes together. Only an
        # explicitly borrowed, retained F32 embedding can skip conversion.
        rust = self.root / "src"
        cpp = self.root / "cpp"
        cpp.mkdir()
        cfg = rust / "config.rs"
        lm = rust / "lib.rs"
        header = cpp / "mitsume_ggml.h"
        direct = cpp / "direct_charlm_sme2.hpp"
        cfg.write_text("    pub mmap: Mmap,\nOk(Self { mmap, data_offset, entries })")
        lm.write_text("    ffn_map: [i32; 64],\n    raw: *mut MgCharLM,\n"
                      "        let c_cfg = MgCharLMConfig {\n"
                      "            max_context: cfg.max_context as usize,\n"
                      "            rev_max_context:")
        header.write_text("    int32_t ffn_map[64];")
        direct.write_text("    std::vector<float> emb_f32;\n"
                          "        if (!load_charlm_emb_f32(tmap, D, emb_f32, emb_rows, emb_dim, err)) return false;\n"
                          "        emb_head.pack_nxk_f32(emb_f32.data(),\n"
                          "                std::memcpy(x_buf.data() + (size_t)t * D, "
                          "emb_f32.data() + (size_t)tid * D, (size_t)D * sizeof(float));\n"
                          "emb_f32.data() + (size_t)tid * emb_dim,")
        wt.linux_mapped_embedding(self.root)
        self.assertIn("std::sync::Arc<Mmap>", cfg.read_text())
        for guard in ('prefix == "lm.shared."', "v.dtype == 0", "Arc::clone(&st.mmap)",
                      "borrow_embedding: i32::from(embedding_owner.is_some())",
                      "_embedding_owner: embedding_owner"):
            self.assertIn(guard, lm.read_text())
        self.assertIn("int32_t borrow_embedding;", header.read_text())
        new = direct.read_text()
        for guard in ("cfg.borrow_embedding", "!v->data", "v->dtype != 0", "v->ndim != 2",
                      "v->shape[0] != cfg.vocab_size", "v->shape[1] != D", "v->nbytes !=",
                      "alignof(float)", "embedding = emb_f32.data();"):
            self.assertIn(guard, new)
        self.assertEqual(new.count("embedding + (size_t)tid"), 2)
        self.assertIn("if (emb_f16.row.empty()) emb_head.pack_nxk_f32(embedding,", new)
        for clause in ("use_int8 && mitsume_cpu::cpu_features().avx2_fma",
                       "mitsume_cpu::cpu_features().f16c", "cfg.vocab_size != cfg.output_vocab_size",
                       "LoadMozkeyMediumEmbedding", "ggml_fp16_to_fp32_row(emb_f16.Lookup(emb_head, tid)"):
            self.assertIn(clause, new)
        with self.assertRaises(ValueError):
            wt.linux_mapped_embedding(self.root)

    def test_drift_before_write(self):
        path = self.root / "CMakeLists.txt"
        path.write_bytes(b"a b b")
        with self.assertRaises(ValueError):
            wt.replace_once(path, ("a", "z"), ("b", "y"))
        self.assertEqual(path.read_bytes(), b"a b b")


if __name__ == "__main__":
    unittest.main()
