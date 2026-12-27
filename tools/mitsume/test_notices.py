# Copyright 2026 Mozkey contributors
# SPDX-License-Identifier: BSD-3-Clause

import hashlib
import io
import os
from pathlib import Path
import tarfile
import tempfile
import unittest
from unittest import mock

import notices


class NoticeTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.cache = self.root / "registry/cache"
        self.index = self.cache / "index"
        self.index.mkdir(parents=True)

    def archive(self, name, docs):
        path = self.index / f"{name}-1.crate"
        with tarfile.open(path, "w:gz") as archive:
            for filename, text in docs.items():
                info = tarfile.TarInfo(f"{name}-1/{filename}")
                info.size = len(text)
                archive.addfile(info, io.BytesIO(text))
        return hashlib.sha256(path.read_bytes()).hexdigest()

    def test_render_includes_attribution_and_licenses(self):
        sha = self.archive("example", {"LICENSE-MIT": b"license text",
                                       "COPYRIGHT": b"holder", "src/lib.rs": b"private code"})
        (self.root / "Cargo.lock").touch()
        kai = self.root / "third_party/kleidiai/kai"
        kai.mkdir(parents=True)
        (kai / "file.c").write_text("// SPDX-FileCopyrightText: Example holder\n")
        with mock.patch.dict(os.environ, {"CARGO_HOME": str(self.root)}), \
                mock.patch.object(notices, "packages", return_value=[("example", "1", sha)]):
            output = notices.render(self.root, "engine", "ggml", "nano")
            self.assertNotIn(b"mitsume-v1-medium", output)
            dual = notices.render(self.root, "engine", "ggml", "nano", "revision")
            self.assertIn(b"mitsume-v1-medium/tree/revision", dual)
            self.assertIn(b"medium/LICENSE", dual)
            packed = notices.render(self.root, "engine", "ggml", "nano", "revision", packed=True)
            self.assertIn(b"mozkey-direct-q8-b64-v1", packed)
            self.assertIn(b"Pruner omitted", packed)
            for filename in (b"direct_charlm_sme2.hpp", b"ggml_charlm.cpp"):
                self.assertIn(filename, packed)
                self.assertNotIn(filename, dual)
                self.assertNotIn(filename, output)
            self.assertNotIn(b"Original weights, config and vocabulary. Q8_0", packed)
            self.assertNotIn(b"Pruner omitted", dual)
        for marker in (b"Example holder", b"license text", b"example-1/COPYRIGHT",
                       b"Mozkey contributions", b"Modified by Mozkey"):
            self.assertIn(marker, output)
        self.assertNotIn(b"private code", output)
        self.assertNotIn(str(self.root).encode(), output)

    def test_bad_archive_or_lock(self):
        self.archive("example", {"LICENSE": b"license text"})
        with self.assertRaisesRegex(ValueError, "mismatched"):
            notices.crate_notices(self.cache, "example", "1", "0" * 64)
        with self.assertRaisesRegex(ValueError, "Cargo.lock"):
            notices.packages(b"unreviewed")

    def test_missing_license(self):
        sha = self.archive("example", {"COPYRIGHT": b"holder"})
        with self.assertRaisesRegex(ValueError, "Missing license"):
            notices.crate_notices(self.cache, "example", "1", sha)

    def test_missing_unicode_notice(self):
        sha = self.archive("unicode-ident", {"LICENSE-MIT": b"text"})
        with self.assertRaisesRegex(ValueError, "Missing Unicode"):
            notices.crate_notices(self.cache, "unicode-ident", "1", sha)

    def test_bsd_placeholder_alone_is_insufficient(self):
        (self.root / "file.h").write_text("// SPDX-License-Identifier: BSD-3-Clause\n")
        with self.assertRaisesRegex(ValueError, "BSD attribution"):
            notices.arm_notices(self.root)


if __name__ == "__main__":
    unittest.main()
