#!/usr/bin/env python3
"""Stage or verify the pinned Stage 2 GGUF for development builds.

No implicit download or replacement. On macOS the Windows staging path doubles
as the source for MOZKEY_ZENZ_MODEL_SOURCE when building the Universal runtime.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import sys
import tempfile
import urllib.error
import urllib.request

ROOT = Path(__file__).resolve().parents[2]
LOCK = "src/zenz_runtime/llama_runtime.lock.json"
REPOSITORY = "Miwa-Keita/nagamochi-v1-stage2-gguf"
REMOTE = "model-Q5_K_M.gguf"
NAME = "nagamochi-v1-stage2-Q5_K_M.gguf"
TARGET = "src/win32/installer/zenz_runtime/models/" + NAME
CHUNK = 1024 * 1024


def require(ok: bool, reason: str) -> None:
    if not ok:
        raise ValueError(reason)


def read_pin(root: Path) -> dict:
    data = json.loads((root / LOCK).read_text(encoding="utf-8-sig"))
    pin = data["model"]
    require(data["schema_version"] == 1 and pin["repository"] == REPOSITORY
            and pin["remote_file"] == REMOTE and pin["file"] == NAME
            and pin["windows_file"] == TARGET, "unexpected model source or target")
    require(bool(re.fullmatch("[a-f0-9]{40}", pin["revision"]))
            and bool(re.fullmatch("[a-fA-F0-9]{64}", pin["sha256"]))
            and type(pin["size_bytes"]) is int and 0 < pin["size_bytes"] <= 128 * CHUNK,
            "invalid model identity")
    return pin


# GGUF v3 scalar types and lengths. Inspect only hash-verified metadata.
SCALARS = {0: "B", 1: "b", 2: "H", 3: "h", 4: "I", 5: "i", 6: "f", 7: "?",
           10: "Q", 11: "q", 12: "d"}
KEYS = ("general.architecture", "tokenizer.ggml.model", "tokenizer.ggml.pre",
        "tokenizer.ggml.unknown_token_id", "tokenizer.ggml.padding_token_id",
        "tokenizer.ggml.bos_token_id", "tokenizer.ggml.eos_token_id",
        "tokenizer.ggml.add_bos_token", "tokenizer.ggml.add_eos_token")


def metadata(stream) -> dict:
    def get(size):
        require(size <= 8 * CHUNK and stream.tell() + size <= 16 * CHUNK,
                "GGUF metadata too large")
        raw = stream.read(size)
        require(len(raw) == size, "truncated GGUF")
        return raw

    def unpack(fmt):
        return struct.unpack("<" + fmt, get(struct.calcsize("<" + fmt)))[0]

    def string():
        return get(unpack("Q"))

    def scalar(kind):
        if kind == 8:
            return string()
        require(kind in SCALARS, "unsupported GGUF type")
        return unpack(SCALARS[kind])

    require(get(4) == b"GGUF" and unpack("I") == 3, "expected GGUF v3")
    require(0 < unpack("Q") <= 65536, "invalid tensor count")
    count = unpack("Q")
    require(0 < count <= 4096, "invalid metadata count")
    fields = {}
    for _ in range(count):
        key, kind = string().decode("utf-8"), unpack("I")
        if kind == 9:
            element, length = unpack("I"), unpack("Q")
            require(length <= 1_000_000, "invalid array length")
            if element == 8:
                for _ in range(length):
                    string()
            else:
                require(element in SCALARS, "unsupported array type")
                get(length * struct.calcsize("<" + SCALARS[element]))
        else:
            value = scalar(kind)
            if key in KEYS:
                require(key not in fields, "duplicate GGUF metadata")
                fields[key] = value.decode("utf-8") if kind == 8 else value
    require(fields.get("general.architecture") == "rwkv7", "expected RWKV-7")
    # Verified in the pinned GGUF. Mixed-token prompts depend on these ids.
    for name, expected in (("unknown_token_id", 0), ("padding_token_id", 1),
                           ("bos_token_id", 2), ("eos_token_id", 3),
                           ("add_bos_token", False), ("add_eos_token", False)):
        actual = fields.get("tokenizer.ggml." + name)
        require(type(actual) is type(expected) and actual == expected,
                "unexpected tokenizer metadata: " + name)
    return {key: fields.get(key) for key in KEYS}


def verify(path: Path, pin: dict) -> dict:
    require(path.is_file() and path.stat().st_size == pin["size_bytes"],
            "missing model or size mismatch")
    with path.open("rb") as stream:
        digest = hashlib.sha256()
        for chunk in iter(lambda: stream.read(CHUNK), b""):
            digest.update(chunk)
        require(digest.hexdigest() == pin["sha256"].lower(), "model SHA-256 mismatch")
        stream.seek(0)
        return metadata(stream)


class HttpsRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        require(newurl.startswith("https://"), "non-HTTPS model redirect")
        return super().redirect_request(req, fp, code, msg, headers, newurl)


def stage(root: Path, pin: dict, source: Path | None, download: bool) -> dict:
    dest = root / TARGET
    require(dest.resolve() == dest and not dest.is_symlink(),
            "linked model path refused")
    if dest.exists():
        return verify(dest, pin)
    require(source is not None or download, "model absent; supply --source or --download")
    dest.parent.mkdir(parents=True, exist_ok=True)
    if source is not None:
        require(source.is_file() and source.stat().st_size == pin["size_bytes"],
                "local model missing or size mismatch")
        reader = source.open("rb")
    else:
        url = f"https://huggingface.co/{REPOSITORY}/resolve/{pin['revision']}/{REMOTE}"
        reader = urllib.request.build_opener(HttpsRedirect()).open(url, timeout=60)
    with reader, tempfile.TemporaryDirectory(dir=dest.parent, prefix=".nagamochi-") as td:
        tmp = Path(td) / NAME
        remaining = pin["size_bytes"]
        with tmp.open("xb") as out:
            while remaining:
                chunk = reader.read(min(CHUNK, remaining))
                require(bool(chunk), "truncated model")
                out.write(chunk)
                remaining -= len(chunk)
            require(not reader.read(1), "oversize model")
        fields = verify(tmp, pin)
        # Publish only complete data, without replacing a concurrent edit.
        os.link(tmp, dest)
        return fields


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--source", type=Path, help="use an existing file, no network")
    group.add_argument("--download", action="store_true", help="allow a pinned build-time download")
    group.add_argument("--verify", type=Path, help="verify only, never write")
    args = parser.parse_args()
    pin = read_pin(ROOT)
    fields = (verify(args.verify, pin) if args.verify is not None else
              stage(ROOT, pin, args.source, args.download))
    print("GGUF=" + json.dumps(fields, ensure_ascii=True, sort_keys=True))
    print(f"NAGAMOCHI_GGUF=PASS Size={pin['size_bytes']} SHA256={pin['sha256']}")


if __name__ == "__main__":
    try:
        main()
    except urllib.error.URLError as exc:
        sys.exit("NAGAMOCHI_GGUF=STOP Download=" + type(exc).__name__)
    except (KeyError, OSError, TypeError, ValueError, struct.error) as exc:
        sys.exit("NAGAMOCHI_GGUF=STOP " + str(exc))
