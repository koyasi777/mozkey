# Copyright 2026 Mozkey contributors
# SPDX-License-Identifier: BSD-3-Clause

"""Build and test the direct-scoring Worker from local, pinned Git objects."""

import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import zipfile

import notices
import pack_medium

ENGINE = "0aa24b877a9fb38aed7cc577715f8633f8ad75d5"
GGML = "4b326040f9303c302abf1ab9703261be2286b167"
NANO = "5a215cb9b37b307a8c61a879e15b4e9a82296b9a"
NANO_FILES = {
    "config.json": "4eb058ebef9c0089b3802c73b163e7cd06eeaf9b7590e7e19475766f7349f2ca",
    "vocab.json": "14cc2904402d95ee037070133d0964663d34145d189dbc9997950d4d8c577bb7",
    "model.safetensors": "1033a6026f485999dbfff62eac9aed7956bcdbcb2ab6f8a6eace09eb7d6f9a79",
    "LICENSE": "cfc7749b96f63bd31c3c42b5c471bf756814053e847c10f3eb003417bc523d30",
    "README.md": "e889ca0ba8041fbd4e793daf3e0df22d2e2ca567331f41ede82f16fb4b4458dd",
}
MEDIUM = "45bda2ec1a10bc71b407940744a03b692f7b5fe8"
MEDIUM_FILES = {
    "LICENSE": "cfc7749b96f63bd31c3c42b5c471bf756814053e847c10f3eb003417bc523d30",
    "README.md": "3c6af5f862aaf68185f1f93a0356287767aa4664ea0cd01588a580f6b08eb2ab",
    "config.json": "f01c1af6daf9289586228464d5ac788912e57901ae71af11856d1b3ec7d75aec",
    "model.safetensors": "672ab473614efece38238f03e98df313440d09c7c424b7c693aba9372316f85b",
    "vocab.json": "14cc2904402d95ee037070133d0964663d34145d189dbc9997950d4d8c577bb7",
}
TOOLS = Path(__file__).resolve().parent
WORKER = "mozkey_mitsume_worker"


def export(repo, revision, dest):
    # Ignore local edits, generated files and checkout-specific line endings.
    with tempfile.TemporaryFile() as archive:
        subprocess.run(
            ["git", "--no-replace-objects", "-c", "core.autocrlf=false",
             "archive", "--format=zip", revision],
            cwd=repo, stdout=archive, check=True,
        )
        with zipfile.ZipFile(archive) as files:
            files.extractall(dest)


def stage_model(source, model, files):
    model.mkdir()
    for name, expected in files.items():
        path = model / name
        shutil.copyfile(source / name, path)
        digest = hashlib.sha256()
        with path.open("rb") as data:
            for block in iter(lambda: data.read(1024 * 1024), b""):
                digest.update(block)
        if digest.hexdigest() != expected:
            raise ValueError(f"Unexpected {model.name} file: {name}")


def prepare(engine, nano, root, medium=None, *, packed=False):
    print(f"engine={ENGINE} ggml={GGML} nano={NANO}", flush=True)
    stage_model(nano, root / "nano", NANO_FILES)
    if packed and not medium:
        raise ValueError("Packed build requires the original Medium bundle")
    if medium:
        print(f"medium={MEDIUM}", flush=True)
        if packed:
            stage_model(medium, root / "medium",
                        {k: v for k, v in MEDIUM_FILES.items() if k != "model.safetensors"})
            pack_medium.pack(medium / "model.safetensors", root / "medium/model.safetensors",
                             MEDIUM_FILES["model.safetensors"])
        else:
            stage_model(medium, root / "medium", MEDIUM_FILES)

    prepare_source(engine, root, packed=packed)


def prepare_source(engine, root, *, packed):
    source = root / "src"
    export(engine, ENGINE, source)
    export(engine / "third_party/ggml", GGML, source / "third_party/ggml")
    # The adapter uses private types in mitsume-ggml. Keep it in the same module.
    crate = source / "crates/mitsume-ggml/src"
    spec = "const MOZKEY_MEDIUM: Option<(&[u8], &[u8], &[u8], usize)> = None;"
    if packed:
        spec = pack_medium.add_loader(crate.parent, root / "medium/model.safetensors")
    with (crate / "lib.rs").open("ab") as lib:
        lib.write(b"\n" + spec.encode("utf-8") + b"\n")
        lib.write(b"\n" + (TOOLS / "direct.rs").read_bytes())
    shutil.copyfile(TOOLS / f"{WORKER}.rs", crate / "bin" / f"{WORKER}.rs")


def build(root):
    target = root / "target"
    env = os.environ.copy()
    for key in ("RUSTFLAGS", "CARGO_ENCODED_RUSTFLAGS", "RUSTC_WRAPPER",
                "RUSTC_WORKSPACE_WRAPPER", "CARGO_BUILD_RUSTC_WRAPPER",
                "CARGO_BUILD_RUSTC_WORKSPACE_WRAPPER", "CARGO_BUILD_TARGET"):
        env.pop(key, None)
    env.update(CARGO_TARGET_DIR=str(target), MOZKEY_NANO_DIR=str(root / "nano"),
               MITSUME_GGML_METAL="0", MITSUME_GGML_CUDA="0", MITSUME_GGML_VULKAN="0")
    env.pop("MOZKEY_MEDIUM_DIR", None)
    if (root / "medium").is_dir():
        env["MOZKEY_MEDIUM_DIR"] = str(root / "medium")
    flags = ["--offline", "--locked", "--release", "-p", "mitsume-ggml",
             "--bin", WORKER]
    binary = WORKER
    if os.name == "nt":
        triple = "x86_64-pc-windows-msvc"
        flags.extend(["--target", triple])
        # Link the Windows system library without patching upstream build.rs.
        env["CARGO_ENCODED_RUSTFLAGS"] = "-Clink-arg=advapi32.lib"
        target /= triple
        binary += ".exe"

    def run(*args):
        subprocess.run(args, cwd=root / "src", env=env, check=True)

    run("rustc", "-Vv")
    run("cargo", "--version")
    run("cmake", "--version")
    run("cargo", "build", *flags)
    run("cargo", "test", *flags, "--", "--include-ignored")
    return target / "release" / binary


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", type=Path, required=True)
    parser.add_argument("--nano", type=Path, required=True)
    parser.add_argument("--medium", type=Path)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--licenses", type=Path,
                        help="Write Windows redistribution notices to a new directory")
    parser.add_argument("--packed-medium-out", type=Path,
                        help="Create a new directory with the x64 direct Q8 Medium bundle")
    args = parser.parse_args()
    packed = args.packed_medium_out is not None
    if packed and (not args.medium or args.packed_medium_out.exists()):
        parser.error("Choose an original --medium and a new --packed-medium-out")
    if args.licenses and args.licenses.exists():
        parser.error("Choose a new licenses directory")
    if args.output.exists():
        parser.error("Choose a new output path")
    with tempfile.TemporaryDirectory(prefix="mw_") as tmp:
        root = Path(tmp).resolve()
        prepare(args.engine, args.nano, root, args.medium, packed=packed)
        binary = build(root)
        if args.licenses:
            source = root / "src"
            content = notices.render(source, ENGINE, GGML, NANO,
                                     MEDIUM if args.medium else None, packed=packed)
            args.licenses.mkdir()
            (args.licenses / notices.NAME).write_bytes(content)
            shutil.copyfile(source / "LICENSE", args.licenses / "mitsume-LICENSE.txt")
            shutil.copyfile(source / "third_party/ggml/LICENSE",
                            args.licenses / "ggml-LICENSE.txt")
        if packed:
            shutil.copytree(root / "medium", args.packed_medium_out)
        with binary.open("rb") as src, args.output.open("xb") as dst:
            shutil.copyfileobj(src, dst)
        shutil.copymode(binary, args.output)


if __name__ == "__main__":
    main()
