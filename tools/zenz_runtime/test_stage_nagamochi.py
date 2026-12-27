"""Synthetic GGUF fixtures. No external IO or model downloads."""
from __future__ import annotations

import hashlib
import io
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch

import runtime_lock as lock
import stage_nagamochi as ng


def string(text: str) -> bytes:
    raw = text.encode("utf-8")
    return struct.pack("<Q", len(raw)) + raw


def fixture(architecture="rwkv7") -> bytes:
    return b"".join([
        struct.pack("<4sIQQ", b"GGUF", 3, 1, 9),
        string("general.architecture"), struct.pack("<I", 8), string(architecture),
        string("tokenizer.ggml.tokens"), struct.pack("<IIQ", 9, 8, 2),
        string("あ"), string("い"),
        string("tokenizer.ggml.token_type"), struct.pack("<IIQII", 9, 4, 2, 0, 1),
        string("tokenizer.ggml.add_bos_token"), struct.pack("<I?", 7, False),
        string("tokenizer.ggml.add_eos_token"), struct.pack("<I?", 7, False),
        string("tokenizer.ggml.unknown_token_id"), struct.pack("<II", 4, 0),
        string("tokenizer.ggml.padding_token_id"), struct.pack("<II", 4, 1),
        string("tokenizer.ggml.bos_token_id"), struct.pack("<II", 4, 2),
        string("tokenizer.ggml.eos_token_id"), struct.pack("<II", 4, 3),
    ])


class ModelStagingTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.source = self.root / "source.gguf"
        self.dest = self.root / ng.TARGET
        self.raw = fixture()
        self.source.write_bytes(self.raw)
        self.pin = dict(ng.read_pin(ng.ROOT), size_bytes=len(self.raw),
                        sha256=hashlib.sha256(self.raw).hexdigest().upper())
        self.lock = self.root / ng.LOCK
        self.lock.parent.mkdir(parents=True)
        self.lock.write_text(json.dumps({"schema_version": 1, "model": self.pin}))

    def test_actual_model_pin_and_package_inputs(self):
        pin = ng.read_pin(ng.ROOT)
        self.assertEqual(pin, lock.read_lock(ng.ROOT)["model"])
        self.assertEqual(pin["size_bytes"], 79340960)
        for key in ("win32", "mac"):
            directory = ng.ROOT / "src" / key / "installer/zenz_runtime"
            self.assertIn("models/" + pin["file"],
                          (directory / "BUILD.bazel").read_text("utf-8"))
            notice = directory / "licenses/nagamochi-v1-stage2-gguf.txt"
            text = notice.read_text("utf-8")
            for item in (pin["revision"], pin["sha256"].lower(), "CC BY-SA 4.0",
                         "Apache License 2.0", "ku-nlp"):
                self.assertIn(item, text)

    def test_no_implicit_download_or_write(self):
        with patch.object(ng.urllib.request, "build_opener") as network:
            with self.assertRaisesRegex(ValueError, "model absent"):
                ng.stage(self.root, self.pin, None, False)
        network.assert_not_called()
        self.assertFalse(self.dest.parent.exists())

    def test_local_copy_verified_and_reused(self):
        fields = ng.stage(self.root, self.pin, self.source, False)
        self.assertEqual(fields["tokenizer.ggml.eos_token_id"], 3)
        self.assertEqual(fields["tokenizer.ggml.bos_token_id"], 2)
        self.assertFalse(fields["tokenizer.ggml.add_bos_token"])
        self.source.unlink()
        with patch.object(ng.urllib.request, "build_opener") as network:
            self.assertEqual(ng.stage(self.root, self.pin, None, True), fields)
        network.assert_not_called()
        self.assertEqual(self.dest.read_bytes(), self.raw)

    def test_no_replacement_of_stale_target(self):
        self.dest.parent.mkdir(parents=True)
        self.dest.write_bytes(b"Z" * len(self.raw))
        with self.assertRaisesRegex(ValueError, "SHA-256"):
            ng.stage(self.root, self.pin, self.source, False)
        self.assertEqual(self.dest.read_bytes(), b"Z" * len(self.raw))

    def test_oversize_truncation_and_wrong_digest_leave_no_payload(self):
        for body in (self.raw + b"x", self.raw[:-1], b"Z" * len(self.raw)):
            with self.subTest(length=len(body)), patch.object(
                    ng.urllib.request, "build_opener") as network:
                network.return_value.open.return_value = io.BytesIO(body)
                with self.assertRaises(ValueError):
                    ng.stage(self.root, self.pin, None, True)
                self.assertEqual(list(self.dest.parent.iterdir()), [])

    def test_model_url_uses_locked_revision(self):
        with patch.object(ng.urllib.request, "build_opener") as network:
            network.return_value.open.return_value = io.BytesIO(self.raw)
            ng.stage(self.root, self.pin, None, True)
            network.return_value.open.assert_called_once_with(
                f"https://huggingface.co/{ng.REPOSITORY}/resolve/"
                f"{self.pin['revision']}/{ng.REMOTE}", timeout=60)
        self.assertEqual(self.dest.read_bytes(), self.raw)

    def test_reject_moving_revision_and_redirected_path(self):
        for changes in ({"revision": "main"}, {"windows_file": "../../target"},
                        {"repository": "another/repo"}):
            with self.subTest(changes=changes):
                self.lock.write_text(json.dumps({"schema_version": 1,
                                                "model": dict(self.pin, **changes)}))
                with self.assertRaises(ValueError):
                    ng.read_pin(self.root)

    def test_reject_malformed_metadata_and_legacy_architecture(self):
        for blob in (self.raw[:4], self.raw[:-1], fixture("gpt2"),
                     self.raw[:-4] + struct.pack("<I", 2),
                     self.raw[:24] + struct.pack("<Q", 2**63)):
            with self.assertRaises(ValueError):
                ng.metadata(io.BytesIO(blob))

    def test_windows_package_gate_checks_identity_and_bytes(self):
        with patch.object(sys, "path", [str(ng.ROOT / "src")] + sys.path):
            from win32.installer.build_installer import verify_nagamochi_model
        ng.stage(self.root, self.pin, self.source, False)
        verify_nagamochi_model(self.dest, self.lock)
        with self.assertRaisesRegex(ValueError, "identity"):
            verify_nagamochi_model(self.source, self.lock)
        self.dest.write_bytes(b"Z" * len(self.raw))
        with self.assertRaisesRegex(ValueError, "SHA-256"):
            verify_nagamochi_model(self.dest, self.lock)


if __name__ == "__main__":
    unittest.main()
