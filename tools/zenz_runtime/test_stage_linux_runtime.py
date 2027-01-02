# Copyright 2026 Mozkey contributors
# SPDX-License-Identifier: BSD-3-Clause
"""Tests for the Linux package boundary. No programs are executed."""
from pathlib import Path
import struct
import tempfile
import unittest
from unittest.mock import patch

import stage_linux_runtime as linux


class LinuxRuntimeTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.output = self.root / "out"
        self.model = self.root / "model"
        self.model.write_bytes(b"fake")
        self.manifest = self.root / "hashes"
        # Use real platform and compatibility checks, but no external tools.
        self.pin = linux.gguf.read_pin(linux.gguf.ROOT)
        self.pin["size_bytes"] = 4
        self.pin_reader = self.enterContext(patch.object(
            linux.gguf, "read_pin", return_value=self.pin))
        self.check_model = self.enterContext(patch.object(linux.gguf, "verify"))
        self.inspect = self.enterContext(patch.object(
            linux.subprocess, "check_output",
            return_value="Requesting program interpreter: /lib64/ld-linux-x86-64.so.2]"
            "\nGNU_RELRO\nGNU_STACK 0 0 0 RW 0x10\n"))
        for name, tokens in linux.REQUIRED.items():
            data = bytearray(64)
            data[:7] = b"\x7fELF\x02\x01\x01"
            struct.pack_into("<HHI", data, 16, 3, 62, 1)
            (self.root / name).write_bytes(data + b"\0".join(tokens))
        self.repin()

    def repin(self):
        lines = [f"{linux.digest(self.root / name)}  {name}\n" for name in linux.REQUIRED]
        self.manifest.write_text("".join(lines), encoding="ascii")

    def stage(self):
        linux.stage(self.root, self.model, self.manifest, self.output)

    def rejected(self):
        with self.assertRaises(ValueError):
            self.stage()
        self.assertFalse(self.output.exists())

    def test_optional_worker_needs_matching_manifest_and_scorer(self):
        def dual():
            linux.stage(self.root, self.model, self.manifest, self.output,
                        avx2=True)
        with self.assertRaisesRegex(ValueError, "AVX2 selection"):
            dual()
        extra = self.root / linux.AVX2
        baseline = self.root / linux.LLAMA
        extra.write_bytes(baseline.read_bytes() + b"\0fast")
        def repin_both():
            self.repin()
            with self.manifest.open("a") as manifest:
                manifest.write(f"{linux.digest(extra)}  {linux.AVX2}\n")
        repin_both()
        self.rejected()
        with self.assertRaisesRegex(ValueError, "Scorer lacks"):
            dual()
        scorer = self.root / linux.SCORER
        scorer.write_bytes(scorer.read_bytes() + b"\0llama-server-avx2")
        repin_both()
        extra.write_bytes(baseline.read_bytes())
        with self.assertRaisesRegex(ValueError, "Unexpected build output"):
            dual()
        repin_both()
        with self.assertRaisesRegex(ValueError, "Identical"):
            dual()
        extra.write_bytes(baseline.read_bytes() + b"\0fast")
        repin_both()
        dual()
        directory = self.output / linux.RUNTIME
        self.assertEqual((directory / linux.AVX2).read_bytes(), extra.read_bytes())
        self.assertEqual((directory / linux.LLAMA).read_bytes(), baseline.read_bytes())
        self.assertEqual(len((self.output / "SHA256SUMS").read_text().splitlines()), 10)

    def test_payload_and_host_are_separate(self):
        self.stage()
        dest = self.output / linux.RUNTIME
        model = dest / "models" / linux.gguf.NAME
        self.check_model.assert_called_once_with(model, self.pin)
        self.assertEqual(self.inspect.call_count, len(linux.REQUIRED))
        self.assertFalse((dest.parent / linux.HOST).exists())
        self.assertIn(linux.digest(self.root / linux.HOST),
                      (self.output / "HOST.sha256").read_text())
        rows = (self.output / "SHA256SUMS").read_text().splitlines()
        self.assertEqual(len(rows), 9)
        for line in rows:
            sha, name = line.split("  ")
            path = self.output / name
            self.assertEqual(linux.digest(path), sha)
            self.assertEqual(path.stat().st_mode & 0o777,
                             0o755 if path.parent == dest else 0o644)

    def test_manifest_is_mandatory_and_unambiguous(self):
        text = self.manifest.read_text()
        for bad in ("", text * 2, text + "x\n", text.replace(linux.HOST, "../host")):
            with self.subTest(length=len(bad)):
                self.manifest.write_text(bad)
                self.rejected()
        self.inspect.assert_not_called()

    def test_host_hash(self):
        (self.root / linux.HOST).write_bytes(b"other")
        self.rejected()
        self.inspect.assert_not_called()

    def test_reject_v1_even_if_locally_hashed(self):
        path = self.root / linux.SCORER
        path.write_bytes(path.read_bytes().replace(b"scorer-v2", b"scorer"))
        self.repin()
        self.rejected()

    def test_reject_fixture_scorer(self):
        path = self.root / linux.SCORER
        path.write_bytes(path.read_bytes() + b"/ng3.sock")
        self.repin()
        self.rejected()

    def test_reject_non_amd64(self):
        path = self.root / linux.LLAMA
        data = bytearray(path.read_bytes())
        struct.pack_into("<H", data, 18, 183)
        path.write_bytes(data)
        self.repin()
        self.rejected()

    def test_incompatible_elf_policy(self):
        good = self.inspect.return_value
        for text in (good + "(RUNPATH)", good.replace(" RW ", " RWE "),
                     good.replace("GNU_RELRO", ""), good.replace("ld-linux", "other")):
            self.inspect.return_value = text
            self.rejected()

    def test_bad_model_leaves_no_package(self):
        self.check_model.side_effect = ValueError("model mismatch")
        self.rejected()

    def test_existing_destination_preserved(self):
        self.output.mkdir()
        sentinel = self.output / "marker"
        sentinel.write_text("keep")
        with self.assertRaises(FileExistsError):
            self.stage()
        self.assertEqual(sentinel.read_text(), "keep")

    def test_no_symlink_alias_for_llama(self):
        path = self.root / linux.LLAMA
        link = self.root / "external"
        path.rename(link)
        try:
            path.symlink_to(link)
        except OSError:
            self.skipTest("symlinks unavailable")
        self.rejected()


if __name__ == "__main__":
    unittest.main()
