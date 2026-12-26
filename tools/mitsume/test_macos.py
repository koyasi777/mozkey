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
        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(
                verify, "STAGE", Path(tmp) / "mitsume_runtime"), mock.patch.object(
                    verify, "signature") as signed:
            root = Path(tmp) / "ZenzRuntime"
            for name in (verify.AI_MODEL, verify.AI_NOTICE, "BUILD-CONTRACT.txt"):
                for folder in (root, Path(tmp) / "zenz_runtime"):
                    path = folder / name
                    path.parent.mkdir(parents=True, exist_ok=True)
                    path.write_bytes(b"fixture")
            (root / "llama-server").touch()
            verify.verify_ai_runtime(root, True)
            self.assertEqual(signed.call_count, 3)
            for stale in ("models/old.gguf", "licenses/zenz-v3.2-small-gguf.txt"):
                with self.subTest(stale=stale):
                    (root / stale).touch()
                    with self.assertRaises(ValueError):
                        verify.verify_ai_runtime(root, True)
                    (root / stale).unlink()
            for name in (verify.AI_MODEL, verify.AI_NOTICE, "BUILD-CONTRACT.txt"):
                with self.subTest(name=name):
                    (root / name).write_bytes(b"different")
                    with self.assertRaises(ValueError):
                        verify.verify_ai_runtime(root, True)
                    (root / name).write_bytes(b"fixture")

    def test_mitsume_only_rejects_leftover_model(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            verify.verify_ai_runtime(root, False)
            (root / "models").mkdir()
            (root / "models/old.gguf").touch()
            with self.assertRaises(ValueError):
                verify.verify_ai_runtime(root, False)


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
