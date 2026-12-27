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
        self.assertEqual(bridge.called, (target or host) in (wt.WIN_ARM, wt.MAC_INTEL))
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

    def test_drift_before_write(self):
        path = self.root / "CMakeLists.txt"
        path.write_bytes(b"a b b")
        with self.assertRaises(ValueError):
            wt.replace_once(path, ("a", "z"), ("b", "y"))
        self.assertEqual(path.read_bytes(), b"a b b")


if __name__ == "__main__":
    unittest.main()
