# Copyright 2026 Mozkey contributors
# SPDX-License-Identifier: BSD-3-Clause

"""Assemble an offline amd64 package payload from a trusted local build.

Use the same prepared tree used by build_worker.build and its locked Cargo
cache. OUTPUT is a new private package workspace, never a live install root.
Its usr/ subtree is the payload. The package builder must assign root:root.
"""

import argparse
import hashlib
from pathlib import Path
import shutil
import stat
import struct

import build_worker as mw
import notices
import pack_medium
import pack_nano


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def regular(path):
    if not stat.S_ISREG(path.lstat().st_mode):
        raise ValueError(f"Expected regular input: {path.name}")


def copy_worker(source, target, expected):
    # Do not execute the staged input to determine its architecture.
    regular(source)
    shutil.copyfile(source, target)
    if digest(target) != expected:
        raise ValueError("Worker digest mismatch")
    with target.open("rb") as stream:
        header = stream.read(64)
    if (len(header) != 64 or header[:7] != b"\x7fELF\x02\x01\x01" or
            struct.unpack_from("<HHI", header, 16) not in
            ((2, 62, 1), (3, 62, 1))):
        raise ValueError("Expected x86-64 ELF executable")
    target.chmod(0o755)


def stage(build, output, worker_sha256, *, medium, expand_nano=False):
    # Reserve the entire destination exclusively. Never overlay an old model
    # directory or leave an apparently usable partial package after failure.
    output.mkdir(mode=0o700)
    try:
        root = output / "usr/lib/mozkey/mitsume"
        root.mkdir(parents=True)
        worker = root / mw.WORKER
        copy_worker(build / "target/release" / mw.WORKER, worker, worker_sha256)
        models = {"nano": mw.NANO_FILES}
        if medium:
            models["medium"] = dict(mw.MEDIUM_FILES)
            models["medium"]["model.safetensors"] = pack_medium.PACKED_SHA256
        for name, files in models.items():
            for filename in files:
                regular(build / name / filename)
            mw.stage_model(build / name, root / name, files)

        if expand_nano:
            pack_nano.expand(root / "nano/model.safetensors")

        src = build / "src"
        licenses = root / "licenses"
        licenses.mkdir()
        for name, path in (("mitsume-engine", src), ("ggml", src / "third_party/ggml")):
            regular(path / "LICENSE")
            shutil.copyfile(path / "LICENSE", licenses / f"{name}-LICENSE.txt")
        content = notices.render(src, mw.ENGINE, mw.GGML, mw.NANO,
                                 mw.MEDIUM if medium else None, packed=medium)
        if expand_nano:
            content += (b"\nNano modified by Mozkey contributors for Linux direct scoring. "
                        b"Adaptive embeddings expanded to float32 offline. "
                        b"Non-LM tensors omitted.\n")
        (licenses / notices.NAME).write_bytes(content)
        manifest = []
        for path in sorted((output / "usr").rglob("*")):
            if path.is_dir():
                path.chmod(0o755)
                continue
            if path != worker:
                path.chmod(0o644)
            manifest.append(f"{digest(path)}  {path.relative_to(output)}\n")
        (output / "usr").chmod(0o755)
        (output / "SHA256SUMS").write_text("".join(manifest), encoding="ascii")
    except BaseException:
        shutil.rmtree(output)
        raise


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--worker-sha256", required=True)
    parser.add_argument("--packed-medium", action="store_true")
    parser.add_argument("--expand-nano", action="store_true",
                        help="precompute the pinned CPU embedding for faster startup")
    args = parser.parse_args()
    stage(args.build, args.output, args.worker_sha256, medium=args.packed_medium,
          expand_nano=args.expand_nano)
