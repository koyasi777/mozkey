# Copyright 2026 Mozkey contributors
# SPDX-License-Identifier: BSD-3-Clause

"""Synthetic, platform-independent tests for macOS packaging decisions."""

from pathlib import Path
import shutil
import sys
import tempfile
import unittest
from unittest import mock

import stage_macos as stage
import verify_macos as verify

SRC = Path(__file__).resolve().parents[2] / "src"
sys.path.insert(0, str(SRC))
from mac import tweak_installer_files as installer


class AiRuntimeTest(unittest.TestCase):
    def test_combined_runtime_requires_one_pinned_model_and_notice(self):
        cpus = {"arm64", "x86_64"}
        with (tempfile.TemporaryDirectory() as tmp,
              mock.patch.object(verify, "STAGE", Path(tmp) / "mitsume_runtime"),
              mock.patch.object(verify, "architectures", return_value=sorted(cpus)) as archs,
              mock.patch.object(verify, "signature") as signed):
            root = Path(tmp) / "ZenzRuntime"
            for name in (verify.AI_MODEL, verify.AI_NOTICE, "BUILD-CONTRACT.txt"):
                for folder in (root, Path(tmp) / "zenz_runtime"):
                    path = folder / name
                    path.parent.mkdir(parents=True, exist_ok=True)
                    path.write_bytes(b"fixture")
            (root / "llama-server").touch()
            verify.verify_ai_runtime(root, True, cpus)
            binaries = ("llama-server", "mozc_zenz_scorer", "mozc_zenz_guard")
            self.assertEqual(signed.call_args_list, [mock.call(root / name) for name in binaries])
            for name in binaries:
                with self.subTest(missing_slice=name):
                    archs.side_effect = lambda path: ["arm64"] if path.name == name else sorted(cpus)
                    with self.assertRaisesRegex(ValueError, f"Missing AI slice: {name}"):
                        verify.verify_ai_runtime(root, True, cpus)
            archs.side_effect = None
            for stale in ("models/old.gguf", "licenses/zenz-v3.2-small-gguf.txt"):
                with self.subTest(stale=stale):
                    (root / stale).touch()
                    with self.assertRaises(ValueError):
                        verify.verify_ai_runtime(root, True, cpus)
                    (root / stale).unlink()
            for name in (verify.AI_MODEL, verify.AI_NOTICE, "BUILD-CONTRACT.txt"):
                with self.subTest(name=name):
                    (root / name).write_bytes(b"different")
                    with self.assertRaises(ValueError):
                        verify.verify_ai_runtime(root, True, cpus)
                    (root / name).write_bytes(b"fixture")

    def test_mitsume_only_rejects_leftover_model(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            verify.verify_ai_runtime(root, False, {"arm64"})
            (root / "models").mkdir()
            (root / "models/old.gguf").touch()
            with self.assertRaises(ValueError):
                verify.verify_ai_runtime(root, False, {"arm64"})


class PackageTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.app = self.root / "root/Library/Input Methods/Mozc.app"
        self.resources = self.app / "Contents/Resources"
        self.resources.mkdir(parents=True)
        self.worker = self.resources / "MitsumeRuntime" / stage.mw.WORKER
        self.xml = self.root / "distribution.xml"
        shutil.copyfile(SRC / "mac/installer/distribution.xml", self.xml)
        self.calls = []

    def sign(self, arch):
        def record(args):
            self.calls.append(Path(args[-1]))

        with mock.patch.object(installer.util, "RunOrDie", side_effect=record), \
                mock.patch.object(installer.subprocess, "check_output", return_value=arch):
            installer.Codesign(str(self.root), "-")

    def test_universal_stages_packed_medium_once(self):
        native, intel = self.root / "arm", self.root / "intel"
        with mock.patch.object(stage.mw, "prepare") as prepare:
            stage.prepare_sources("engine", "nano", native, "original", intel)
            self.assertEqual(prepare.call_args_list, [
                mock.call("engine", "nano", native, "original", packed=True),
                mock.call("engine", native / "nano", intel, native / "medium",
                          packed=True, prepacked=True),
            ])

    def test_universal_requires_arm_licenses_on_intel(self):
        (self.root / "nano").mkdir()
        (self.root / "licenses").mkdir()
        notice = self.root / "licenses" / stage.notices.NAME
        notice.write_bytes(b"notices")
        with mock.patch.object(stage.mw, "NANO_FILES", {}), mock.patch.object(stage, "LICENSES", {}):
            with self.assertRaisesRegex(ValueError, "Unexpected licenses"):
                stage.validate_assets(self.root, stage.digest(notice), universal=True)

    def test_merge_requires_both_slices(self):
        with mock.patch.object(stage.subprocess, "check_output",
                               side_effect=["arm64", "x86_64", "arm64"]), \
                mock.patch.object(stage.subprocess, "run") as run:
            with self.assertRaisesRegex(ValueError, "architecture"):
                stage.merge_workers("a", "b", self.root / "merged")
            run.assert_called_once()

    def test_standard_and_zenz_unchanged(self):
        old = self.xml.read_bytes()
        self.sign("arm64")
        self.assertEqual(self.calls, [self.app])
        zenz = self.resources / "ZenzRuntime/llama-server"
        zenz.parent.mkdir()
        zenz.touch()
        self.calls.clear()
        self.sign("arm64")
        self.assertEqual(self.calls, [zenz, self.app])
        self.assertEqual(old, self.xml.read_bytes())

    def test_installed_checks_both_models_before_probing(self):
        runtime = self.worker.parent
        for name in ("nano", "licenses"):
            (runtime / name).mkdir(parents=True)
        self.worker.touch(mode=0o755)
        (runtime / "licenses" / stage.notices.NAME).write_bytes(b"notices")
        probe = (self.root / "probe").resolve()
        weights = runtime / "medium/model.safetensors"
        nano = mock.call([str(probe), "--installed"], timeout=15, check=True)
        medium = mock.call([str(probe), "--installed", "--medium"], timeout=15, check=True)

        def inspect(*args):
            with mock.patch.object(sys, "argv", ["verify", "--installed", str(probe), *args]):
                verify.main()

        with (mock.patch.object(verify, "INSTALLED_APP", self.app),
              mock.patch("builtins.print"),
              mock.patch.object(verify, "verify_worker", return_value={"arm64"}),
              mock.patch.object(verify, "signature"),
              mock.patch.object(verify, "observe_converter", return_value="NOT_OBSERVED"),
              mock.patch.object(verify.subprocess, "run") as run,
              mock.patch.object(stage, "STAGE", runtime),
              mock.patch.object(stage, "LICENSES", {}),
              mock.patch.object(stage.mw, "NANO_FILES", {}),
              mock.patch.object(stage.mw, "MEDIUM_FILES", {})):
            inspect()
            self.assertEqual(run.call_args_list, [nano])
            run.reset_mock()
            with self.assertRaisesRegex(ValueError, "runtime layout"):
                inspect("--medium")
            weights.parent.mkdir()
            weights.write_bytes(b"packed")
            with self.assertRaisesRegex(ValueError, "runtime layout"):
                inspect()
            with self.assertRaisesRegex(ValueError, "model.safetensors"):
                inspect("--medium")
            run.assert_not_called()
            with mock.patch.object(stage.mw.pack_medium, "PACKED_SHA256", stage.digest(weights)):
                inspect("--medium")
            self.assertEqual(run.call_args_list, [nano, medium])

    def test_observe_only_real_converter_child(self):
        images = {10: self.resources / "MozcConverter.app/Contents/MacOS/MozcConverter",
                  11: self.worker}
        procs = {("-x", "MozcConverter"): [10], ("-P", "10"): [11]}

        def observed():
            return verify.converter_child(self.resources, lambda *a: procs[a], images.get)

        self.assertTrue(observed())
        images[10] = self.root / "nano_process_test"
        self.assertFalse(observed())
        images[10] = self.resources / "MozcConverter.app/Contents/MacOS/MozcConverter"
        images[11] = self.root / self.worker.name
        self.assertFalse(observed())
        procs[("-P", "10")] = []
        self.assertFalse(observed())

    def test_native_signing_order(self):
        self.worker.parent.mkdir()
        self.worker.touch(mode=0o644)
        self.sign("arm64")
        self.assertEqual(self.calls, [self.worker, self.app])
        self.assertEqual(self.worker.stat().st_mode & 0o777, 0o755)
        self.assertIn('hostArchitectures="arm64"', self.xml.read_text())

    def test_combined(self):
        self.worker.parent.mkdir()
        self.worker.touch()
        zenz = self.resources / "ZenzRuntime/llama-server"
        zenz.parent.mkdir()
        zenz.touch()
        self.sign("x86_64")
        self.assertCountEqual(self.calls[:-1], [zenz, self.worker])
        self.assertEqual(self.calls[-1], self.app)
        self.assertIn('hostArchitectures="x86_64"', self.xml.read_text())

    def test_universal_preserves_distribution_and_checks_app_slices(self):
        self.worker.parent.mkdir()
        self.worker.touch()
        (self.resources / "ConfigDialog.app").mkdir()
        with self.assertRaisesRegex(ValueError, "KleidiAI"):
            self.sign("arm64 x86_64")
        licenses = self.worker.parent / "licenses"
        licenses.mkdir()
        for name in stage.KLEIDIAI_LICENSES:
            (licenses / name).write_text("test", encoding="utf-8")
        old = self.xml.read_bytes()
        for order in ("arm64 x86_64", "x86_64 arm64"):
            with self.subTest(order=order), \
                    mock.patch.object(installer.util, "RunOrDie") as run, \
                    mock.patch.object(installer.subprocess, "check_output", return_value=order):
                installer.Codesign(str(self.root), "-")
                checks = [c.args[0] for c in run.call_args_list if c.args[0][0] == "/usr/bin/lipo"]
                self.assertEqual({Path(c[1]).name for c in checks},
                                 {"Mozc", "MozcConverter", "ConfigDialog"})
                for check in checks:
                    self.assertEqual(check[2:], ["-verify_arch", "arm64", "x86_64"])
                signed = [Path(c.args[0][-1]) for c in run.call_args_list
                          if c.args[0][0] == "/usr/bin/codesign"]
                self.assertEqual(signed[0], self.worker)
                self.assertEqual(signed[-1], self.app)
                self.assertEqual(self.xml.read_bytes(), old)

    def test_invalid_worker_architectures(self):
        self.worker.parent.mkdir()
        self.worker.touch()
        for invalid in ("", "arm64 arm64", "x86_64 arm64 i386", "arm64e x86_64"):
            with self.subTest(arch=invalid), self.assertRaises(ValueError):
                self.sign(invalid)
        self.assertFalse(self.calls)

    def test_universal_identity_and_dependencies(self):
        # The Intel slice must be checked even when running on Apple Silicon.
        changed = ""

        def output(cmd, text):
            if cmd[0].endswith("lipo"):
                return "x86_64 arm64" if Path(cmd[-1]) == self.worker else "arm64 x86_64"
            self.assertEqual(cmd[:2], ["/usr/bin/otool", "-arch"])
            cpu, mode, path = cmd[2:]
            intel = cpu == "x86_64"
            if mode == "-L":
                dep = "/tmp/bad" if changed == "dylib" and intel else "/usr/lib/libSystem.B.dylib"
                return f"{path}:\n  {dep}\n"
            self.assertEqual(mode, "-l")
            digit = "1" if intel else "2"
            if changed == "uuid" and intel and Path(path) == self.worker:
                digit = "3"
            return "    uuid " + digit * 8 + "-0011-2233-4455-66778899AABB\n"

        with mock.patch.object(verify.platform, "machine", return_value="arm64"), \
                mock.patch.object(verify.subprocess, "check_output", side_effect=output):
            self.assertEqual(verify.verify_worker(self.worker), {"arm64", "x86_64"})
            changed = "uuid"
            with self.assertRaisesRegex(ValueError, "identity"):
                verify.verify_worker(self.worker)
            changed = "dylib"
            with self.assertRaisesRegex(ValueError, "dependencies"):
                verify.verify_worker(self.worker)

    def test_missing_redirected_or_wrong_worker(self):
        self.worker.parent.mkdir()
        with self.assertRaises(ValueError):
            self.sign("arm64")
        self.worker.symlink_to(self.xml)
        with self.assertRaises(ValueError):
            self.sign("arm64")
        self.worker.unlink()
        self.worker.touch()
        with self.assertRaises(ValueError):
            self.sign("invalid")
        self.assertFalse(self.calls)

    def test_medium_stage_requires_packed_weights_and_original_config(self):
        for name in ("nano", "licenses", "medium"):
            (self.root / name).mkdir()
        notice = self.root / "licenses" / stage.notices.NAME
        notice.write_bytes(b"notices")
        config = self.root / "medium/config.json"
        config.write_bytes(b"{}")
        weights = self.root / "medium/model.safetensors"
        weights.write_bytes(b"original")
        source = {p.name: stage.digest(p) for p in (config, weights)}
        original = source[weights.name]
        weights.write_bytes(b"packed")
        with (mock.patch.object(stage.mw, "NANO_FILES", {}),
              mock.patch.object(stage, "LICENSES", {}),
              mock.patch.object(stage.mw, "MEDIUM_FILES", source),
              mock.patch.object(stage.mw.pack_medium, "PACKED_SHA256", stage.digest(weights))):
            def validate():
                stage.validate_assets(self.root, stage.digest(notice), medium=True)

            validate()
            self.assertEqual(source[weights.name], original)
            weights.write_bytes(b"original")
            with self.assertRaisesRegex(ValueError, "model.safetensors"):
                validate()
            weights.write_bytes(b"packed")
            config.write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError, "config.json"):
                validate()
            config.write_bytes(b"{}")
            (weights.parent / "original.safetensors").touch()
            with self.assertRaisesRegex(ValueError, "Unexpected medium contents"):
                validate()

    def test_rejects_assets_outside_scoring_set(self):
        asset = self.root / "nano/config.json"
        asset.parent.mkdir()
        asset.write_bytes(b"{}")
        (self.root / "licenses").mkdir()
        notice = self.root / "licenses" / stage.notices.NAME
        notice.write_bytes(b"notices")
        notice_sha = stage.digest(notice)
        with mock.patch.object(stage.mw, "NANO_FILES", {"config.json": stage.digest(asset)}), \
                mock.patch.object(stage, "LICENSES", {}):
            stage.validate_assets(self.root, notice_sha)
            notice.write_bytes(b"changed")
            with self.assertRaises(ValueError):
                stage.validate_assets(self.root, notice_sha)
            notice.write_bytes(b"notices")
            extra = asset.parent / "lexicon.dict"
            extra.touch()
            with self.assertRaises(ValueError):
                stage.validate_assets(self.root, notice_sha)
            extra.unlink()
            asset.write_bytes(b"changed")
            with self.assertRaises(ValueError):
                stage.validate_assets(self.root, notice_sha)
            asset.unlink()
            asset.symlink_to(self.xml)
            with self.assertRaises(ValueError):
                stage.validate_assets(self.root, notice_sha)


if __name__ == "__main__":
    unittest.main()
