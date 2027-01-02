# Copyright 2026 Mozkey contributors
# SPDX-License-Identifier: BSD-3-Clause

import hashlib
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
import stage_linux as linux


class LinuxStageTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.build = self.root / "build"
        self.out = self.root / "stage"
        self.worker = self.build / "target/release" / linux.mw.WORKER
        self.worker.parent.mkdir(parents=True)
        self.worker.write_bytes(b"\x7fELF\x02\x01\x01" + bytes(9) +
                                b"\x03\0\x3e\0\x01\0\0\0" + bytes(40))
        self.sha = hashlib.sha256(self.worker.read_bytes()).hexdigest()

    def test_foreign_architecture(self):
        self.worker.write_bytes(bytes(64))
        with self.assertRaisesRegex(ValueError, "x86-64"):
            linux.stage(self.build, self.out, linux.digest(self.worker), medium=False)
        self.assertFalse(self.out.exists())

    def test_digest_mismatch(self):
        with self.assertRaisesRegex(ValueError, "digest"):
            linux.stage(self.build, self.out, "0" * 64, medium=True)
        self.assertFalse(self.out.exists())

    def test_existing_output_untouched(self):
        self.out.mkdir()
        marker = self.out / "owned"
        marker.write_bytes(b"existing")
        with self.assertRaises(FileExistsError):
            linux.stage(self.build, self.out, self.sha, medium=True)
        self.assertEqual(marker.read_bytes(), b"existing")

    def test_symlink_input(self):
        target = self.root / "other"
        self.worker.rename(target)
        self.worker.symlink_to(target)
        with self.assertRaisesRegex(ValueError, "regular"):
            linux.stage(self.build, self.out, self.sha, medium=True)
        self.assertFalse(self.out.exists())

    def test_broken_asset(self):
        (self.build / "nano").mkdir()
        for name in linux.mw.NANO_FILES:
            (self.build / "nano" / name).write_bytes(b"wrong")
        with self.assertRaisesRegex(ValueError, "Unexpected nano"):
            linux.stage(self.build, self.out, self.sha, medium=False)
        self.assertFalse(self.out.exists())

    def test_missing_notice_aborts(self):
        for rel in ("src", "src/third_party/ggml"):
            path = self.build / rel
            path.mkdir(parents=True)
            (path / "LICENSE").write_text("test")
        with patch.object(linux.mw, "NANO_FILES", {}), patch.object(
                linux.notices, "render", side_effect=ValueError("notice")):
            with self.assertRaisesRegex(ValueError, "notice"):
                linux.stage(self.build, self.out, self.sha, medium=False)
        self.assertFalse(self.out.exists())


if __name__ == "__main__":
    unittest.main()
