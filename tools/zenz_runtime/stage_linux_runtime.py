#!/usr/bin/env python3
# Copyright 2026 Mozkey contributors
# SPDX-License-Identifier: BSD-3-Clause

"""Stage the optional Linux amd64 Nagamochi runtime, offline.

The caller supplies a trusted manifest of build outputs. The host belongs to
the main package, not the add-on. Do not infer trust from embedded strings.
"""
from __future__ import annotations

import argparse
import hashlib
import mmap
from pathlib import Path
import re
import shutil
import stat
import struct
import subprocess

import stage_nagamochi as gguf
from stage_nagamochi import require

HOST = "mozc_server"
SCORER = "mozc_zenz_scorer"
LLAMA = "llama-server"
AVX2 = "llama-server-avx2"
RUNTIME = Path("usr/lib/mozkey/ZenzRuntime")
# These are compatibility checks on already authenticated inputs. In particular
# a launcher and guard can be shared, but the server and scorer must agree.
REQUIRED = {
    HOST: (b"/scorer-v2.sock", b"mozc_zenz_launcher"),
    SCORER: (b"/scorer-v2.sock", gguf.NAME.encode(), b"mozc_zenz_guard"),
    "mozc_zenz_launcher": (SCORER.encode(), b"/proc/self/exe"),
    "mozc_zenz_guard": (b"--api-key-file", b"/proc/self/fd/25"),
    LLAMA: (b"--mozkey-zenz-dual-liveness-v1", b"gpt2-small-japanese-char"),
}


def regular(path: Path) -> None:
    require(stat.S_ISREG(path.lstat().st_mode), f"Not a regular input: {path.name}")


def digest(path: Path) -> str:
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def read_hashes(path: Path) -> dict[str, str]:
    regular(path)
    entries = {}
    for line in path.read_text(encoding="ascii").splitlines():
        match = re.fullmatch(r"([0-9a-f]{64})  ([A-Za-z0-9_.-]+)", line)
        require(match is not None, "Malformed build manifest")
        sha, name = match.groups()
        require(name not in entries and name not in (".", ".."), "Ambiguous build manifest")
        entries[name] = sha
    require(REQUIRED.keys() <= entries.keys(), "Incomplete build manifest")
    return entries


def check_elf(path: Path, expected: str) -> None:
    name = path.name
    regular(path)
    require(digest(path) == expected, f"Unexpected build output: {name}")
    with path.open("rb") as f:
        header = f.read(64)
        require(len(header) == 64 and header[:7] == b"\x7fELF\x02\x01\x01" and
                struct.unpack_from("<HHI", header, 16) in ((2, 62, 1), (3, 62, 1)),
                f"Expected an amd64 ELF program: {name}")
        with mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as data:
            require(all(data.find(marker) >= 0 for marker in REQUIRED[LLAMA if name == AVX2 else name]),
                    f"Incompatible runtime: {name}")
            if name == SCORER:
                require(data.find(b"/ng3.sock") < 0 and
                        data.find(b"MOZKEY_NG3_PROBE_ISOLATED_V1") < 0,
                        "Test-only scorer")
    # Inspect without running the staged programs or their loader.
    info = subprocess.check_output(
        ["/usr/bin/readelf", "-Wld", "--", str(path)], env={"LC_ALL": "C"}, text=True)
    require("Requesting program interpreter: /lib64/ld-linux-x86-64.so.2]" in info
            and "GNU_RELRO" in info and re.search(r"GNU_STACK[^\n]+\sRW\s", info)
            and not re.search(r"\((RPATH|RUNPATH|TEXTREL)\)", info),
            f"Unexpected ELF layout: {name}")


def notices(dest: Path, pin: dict) -> None:
    # Reuse the reviewed model attribution. Do not copy platform-specific
    # statements about the macOS package into the Linux manifest.
    source = gguf.ROOT / "src/mac/installer/zenz_runtime/licenses"
    dest.mkdir()
    for name in ("Apache-2.0.txt", "llama.cpp-MIT.txt"):
        regular(source / name)
        shutil.copyfile(source / name, dest / name)
    model = "nagamochi-v1-stage2-gguf.txt"
    regular(source / model)
    text = (source / model).read_text(encoding="utf-8")
    platform = "Only macOS builds with the optional AI runtime include this model."
    require(text.count(platform) == 1 and pin["revision"] in text and
            pin["sha256"].lower() in text, "Review the model notice")
    (dest / model).write_text(text.replace(
        platform, "Linux builds with this optional runtime include this model."),
        encoding="utf-8")
    (dest / "THIRD_PARTY_NOTICES.md").write_text(
        "Linux amd64 optional local inference runtime\n\n"
        "Nagamochi v1 Stage 2 GGUF by Miwa-Keita and the embedded tokenizer\n"
        "See nagamochi-v1-stage2-gguf.txt and Apache-2.0.txt.\n\n"
        "llama.cpp and ggml, built with the Mozkey local runtime patches\n"
        "https://github.com/ggml-org/llama.cpp/tree/"
        "620d2225cc436ab0b001e3200e590e3b286ef9ab\nSee llama.cpp-MIT.txt.\n",
        encoding="utf-8")


def stage(binary_dir: Path, model: Path, manifest: Path, output: Path,
          *, avx2: bool = False) -> None:
    hashes = read_hashes(manifest)
    require(avx2 == (AVX2 in hashes), "AVX2 selection and manifest differ")
    if avx2:
        require(hashes[AVX2] != hashes[LLAMA], "Identical CPU variants")
    programs = [*REQUIRED, AVX2] if avx2 else list(REQUIRED)
    pin = gguf.read_pin(gguf.ROOT)
    regular(model)
    require(model.stat().st_size == pin["size_bytes"], "Unexpected GGUF size")
    check_elf(binary_dir / HOST, hashes[HOST])
    # Never overwrite a prior package, even if its contents are incomplete.
    output.mkdir(mode=0o700)
    try:
        runtime = output / RUNTIME
        runtime.mkdir(parents=True)
        for name in programs:
            if name == HOST:
                continue
            regular(binary_dir / name)
            target = runtime / name
            shutil.copyfile(binary_dir / name, target)
            check_elf(target, hashes[name])
            if avx2 and name == SCORER:
                # The scorer must know the fixed, package-private name.
                with target.open("rb") as f:
                    with mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as data:
                        require(data.find(AVX2.encode("ascii")) >= 0, "Scorer lacks CPU dispatch")
            target.chmod(0o755)
        models = runtime / "models"
        models.mkdir()
        target = models / gguf.NAME
        shutil.copyfile(model, target)
        gguf.verify(target, pin)
        notices(runtime / "licenses", pin)
        lines = []
        usr = output / "usr"
        usr.chmod(0o755)
        for path in sorted(usr.rglob("*")):
            if path.is_dir():
                path.chmod(0o755)
            else:
                if path.parent != runtime:
                    path.chmod(0o644)
                lines.append(f"{digest(path)}  {path.relative_to(output)}\n")
        (output / "SHA256SUMS").write_text("".join(lines), encoding="ascii")
        # Bind the separate core package for package builders; never install
        # a second copy of mozc_server as part of the optional payload.
        (output / "HOST.sha256").write_text(
            f"{hashes[HOST]}  usr/lib/mozkey/{HOST}\n", encoding="ascii")
    except BaseException:
        shutil.rmtree(output)
        raise


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary_dir", type=Path)
    parser.add_argument("model", type=Path)
    parser.add_argument("manifest", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--avx2", action="store_true",
                        help="also require the pinned x86-64 AVX2 worker")
    args = parser.parse_args()
    stage(args.binary_dir, args.model, args.manifest, args.output, avx2=args.avx2)
