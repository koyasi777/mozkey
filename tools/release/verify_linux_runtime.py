# Copyright 2027 Mozkey contributors
# SPDX-License-Identifier: BSD-3-Clause
"""Verify a staged Linux package against independent build manifests.

Run on a private, quiescent packaging or test-install tree. Does not execute
any file from the package. The manifests must come from the trusted build,
not from the package being verified. The default scope is the private runtime
trees and their server. --desktop additionally binds that server to the
renderer, settings tool and the selected input frameworks' registration and
executables. Other installed applications may coexist. Use --architecture
for release checks to bind every executable and module to one ELF target.
This checks the file headers, not ABI dependencies or CPU feature levels.
"""

import argparse
import hashlib
from pathlib import Path
import re
import stat
import struct

BASE = "usr/lib/mozkey"
SERVER = f"{BASE}/mozc_server"
MS = f"{BASE}/mitsume"
NG = f"{BASE}/ZenzRuntime"
PROGRAMS = {SERVER, f"{MS}/mozkey_mitsume_worker"} | {
    f"{NG}/{name}" for name in
    ("llama-server", "mozc_zenz_guard", "mozc_zenz_launcher", "mozc_zenz_scorer")
}
AVX2 = f"{NG}/llama-server-avx2"
NAGA = {p for p in PROGRAMS if p.startswith(NG + "/")} | {
    f"{NG}/licenses/{name}" for name in
    ("Apache-2.0.txt", "THIRD_PARTY_NOTICES.md", "llama.cpp-MIT.txt",
     "nagamochi-v1-stage2-gguf.txt")
} | {f"{NG}/models/nagamochi-v1-stage2-Q5_K_M.gguf"}


def model(name: str) -> set[str]:
    return {f"{MS}/{name}/{file}" for file in (
        "LICENSE", "README.md", "model.safetensors", "config.json", "vocab.json")}


MITSUME = {f"{MS}/mozkey_mitsume_worker"} | model("nano") | {
    f"{MS}/licenses/{name}" for name in
    ("Mitsume-notices.txt", "ggml-LICENSE.txt", "mitsume-engine-LICENSE.txt")
}


def read_manifest(path: Path, expected: set[str]) -> dict[str, str]:
    result = {}
    for line in path.read_text(encoding="ascii").splitlines():
        match = re.fullmatch(r"([0-9a-f]{64})  (.+)", line)
        if not match or match[2] not in expected or match[2] in result:
            raise ValueError(f"Invalid entry in {path.name}")
        result[match[2]] = match[1]
    if set(result) != expected:
        raise ValueError(f"Incomplete manifest {path.name}")
    return result


def check_directory(path: Path) -> None:
    mode = path.lstat().st_mode
    if not stat.S_ISDIR(mode) or mode & 0o022:
        raise ValueError(f"Invalid runtime directory {path}")


IBUS = "usr/lib/ibus-mozkey/ibus-engine-mozkey"
IBUS_COMPONENT = "usr/share/ibus/component/mozkey.xml"
FCITX_CONFIG = {"usr/share/fcitx5/addon/mozkey.conf",
                "usr/share/fcitx5/inputmethod/mozkey.conf"}
# ELF gABI, chapter 2 and appendix A. Both supported ports are ELF64 LSB.
ELF_MACHINE = {"x86_64-linux-gnu": 62, "aarch64-linux-gnu": 183}
MULTIARCH = tuple(ELF_MACHINE)


def check_target(header: bytes, architecture: str, path: str) -> None:
    if len(header) != 64 or header[:7] != b"\x7fELF\x02\x01\x01":
        raise ValueError(f"Expected a little-endian ELF64 header in {path}")
    kind, machine, version = struct.unpack_from("<HHI", header, 16)
    size, = struct.unpack_from("<H", header, 52)
    if (architecture not in ELF_MACHINE or machine != ELF_MACHINE[architecture]
            or kind not in ((3,) if path.endswith(".so") else (2, 3))
            or version != 1 or size != 64):
        raise ValueError(f"ELF target mismatch in {path}")


def verify_files(root: Path, expected: dict[str, str], programs: set[str],
                 architecture: str | None = None) -> None:
    for path, digest in sorted(expected.items()):
        item = root / path
        mode = item.lstat().st_mode
        required = 0o755 if path in programs else 0o644
        if not stat.S_ISREG(mode) or stat.S_IMODE(mode) != required:
            raise ValueError(f"Incorrect file type or mode {path}")
        with item.open("rb") as stream:
            if architecture is not None and path in programs:
                check_target(stream.read(64), architecture, path)
                stream.seek(0)
            actual = hashlib.file_digest(stream, "sha256").hexdigest()
        if digest != actual:
            raise ValueError(f"Build mismatch {path}")


def verify_desktop(root: Path, server_hash: str, manifest: Path, *,
                   ibus: bool, fcitx5: str | None,
                   architecture: str | None = None) -> int:
    # Derive the allowlist from the requested installation, never the tree or
    # its manifest. Shared parent directories may contain unrelated files.
    if not ibus and not fcitx5:
        raise ValueError("Select at least one input framework")
    programs = {SERVER, f"{BASE}/mozc_tool", f"{BASE}/mozc_renderer"}
    data = set()
    if ibus:
        programs.add(IBUS)
        data.add(IBUS_COMPONENT)
    if fcitx5 is not None:
        if fcitx5 not in MULTIARCH:
            raise ValueError("Unsupported Fcitx5 multiarch directory")
        if architecture is not None and architecture != fcitx5:
            raise ValueError("Fcitx5 directory differs from selected ELF target")
        programs.add(f"usr/lib/{fcitx5}/fcitx5/fcitx5-mozkey.so")
        data.update(FCITX_CONFIG)
    expected = read_manifest(manifest, programs | data)
    if expected[SERVER] != server_hash:
        raise ValueError("Server and desktop manifests differ")
    parents = {parent for path in expected for parent in Path(path).parents}
    for parent in sorted(parents, key=lambda p: len(p.parts)):
        check_directory(root / parent)
    # Private program directories must not retain an obsolete launcher or
    # module after upgrade. Runtime subtrees are checked by verify(). Never
    # enumerate shared system registration or plug-in directories.
    private = [Path(BASE)]
    if ibus:
        private.append(Path(IBUS).parent)
    for directory in private:
        for item in (root / directory).iterdir():
            relative = item.relative_to(root).as_posix()
            if relative in (NG, MS):
                check_directory(item)
            elif relative not in expected:
                raise ValueError(f"Unexpected desktop entry {relative}")
    verify_files(root, expected, programs, architecture)
    return len(expected)


def verify(root: Path, host: Path, naga: Path, mitsume: Path, *,
           medium: bool = False, avx2: bool = False, desktop: Path | None = None,
           ibus: bool = False, fcitx5: str | None = None,
           architecture: str | None = None) -> int:
    """Check all three manifests as one build, including optional Medium."""
    expected = read_manifest(host, {SERVER})
    if avx2 and architecture != "x86_64-linux-gnu":
        raise ValueError("AVX2 requires an explicit x86_64-linux-gnu target")
    extra = {AVX2} if avx2 else set()
    expected.update(read_manifest(naga, NAGA | extra))
    if avx2 and expected[AVX2] == expected[f"{NG}/llama-server"]:
        raise ValueError("Identical CPU variants")
    expected.update(read_manifest(mitsume, MITSUME | (model("medium") if medium else set())))
    check_directory(root)
    for directory in ("usr", "usr/lib", BASE):
        check_directory(root / directory)
    # Walk explicitly so ignored I/O errors, links or foreign objects cannot
    # hide retired models or untracked executables in the two private trees.
    directories = {parent for path in expected for parent in Path(path).parents}
    pending = [Path(NG), Path(MS)]
    while pending:
        directory = pending.pop()
        check_directory(root / directory)
        for child in (root / directory).iterdir():
            relative = child.relative_to(root)
            if relative in directories:
                pending.append(relative)
            elif relative.as_posix() not in expected:
                raise ValueError(f"Unexpected package entry {relative}")
    verify_files(root, expected, PROGRAMS | extra, architecture)
    if desktop is None:
        if ibus or fcitx5 is not None:
            raise ValueError("Missing desktop manifest")
        return len(expected)
    # The two manifests share exactly one path, the server.
    return len(expected) - 1 + verify_desktop(
        root, expected[SERVER], desktop, ibus=ibus, fcitx5=fcitx5,
        architecture=architecture)



if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ("root", "host", "naga", "mitsume"):
        parser.add_argument(arg, type=Path)
    parser.add_argument("--avx2", action="store_true")
    parser.add_argument("--medium", action="store_true")
    parser.add_argument("--desktop", type=Path)
    parser.add_argument("--ibus", action="store_true")
    parser.add_argument("--fcitx5", choices=MULTIARCH)
    parser.add_argument("--architecture", choices=MULTIARCH)
    print("Verified files", verify(**vars(parser.parse_args())))
