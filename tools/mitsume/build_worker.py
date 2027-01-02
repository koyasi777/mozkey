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
import worker_target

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


def prepare(engine, nano, root, medium=None, *, packed=False, prepacked=False):
    print(f"engine={ENGINE} ggml={GGML} nano={NANO}", flush=True)
    stage_model(nano, root / "nano", NANO_FILES)
    if prepacked and not packed:
        raise ValueError("Prepacked Medium requires the packed loader")
    if packed and not medium:
        raise ValueError("Packed build requires the original Medium bundle")
    if medium:
        print(f"medium={MEDIUM}", flush=True)
        if prepacked:
            stage_model(medium, root / "medium",
                        {**MEDIUM_FILES, "model.safetensors": pack_medium.PACKED_SHA256})
        elif packed:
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


def linux_source_paths(root, env):
    """Map Rust source locations (including panic sites) in release workers."""
    cargo = Path(env.get("CARGO_HOME") or Path.home() / ".cargo")
    flags = []
    # Rust applies the last match. Keep exported sources independent of
    # whether cargo's cache happens to be placed inside the build directory.
    for path, name in ((cargo, "cargo"), (root, "mitsume")):
        source = str(path.resolve())
        if "\x1f" in source:
            raise ValueError("Invalid separator in Linux build path")
        flags.append(f"--remap-path-prefix={source}=/mozkey/{name}")
    return flags


def build(root, *, target=None, sysroot=None, json_messages=False, cargo_cwd=None):
    """Build an exported worker tree. Only run tests on the matching host."""
    env = os.environ.copy()
    for key in ("RUSTFLAGS", "CARGO_ENCODED_RUSTFLAGS", "RUSTC_WRAPPER",
                "RUSTC_WORKSPACE_WRAPPER", "CARGO_BUILD_RUSTC_WRAPPER",
                "CARGO_BUILD_RUSTC_WORKSPACE_WRAPPER", "CARGO_BUILD_TARGET",
                "CARGO_BUILD_TARGET_DIR", "CARGO_BUILD_BUILD_DIR", "MOZKEY_BRIDGE"):
        env.pop(key, None)
    output = root / "target"
    env.update(CARGO_TARGET_DIR=str(output), MOZKEY_NANO_DIR=str(root / "nano"),
               MITSUME_GGML_METAL="0", MITSUME_GGML_CUDA="0", MITSUME_GGML_VULKAN="0")
    env.pop("MOZKEY_MEDIUM_DIR", None)
    if (root / "medium").is_dir():
        env["MOZKEY_MEDIUM_DIR"] = str(root / "medium")
    info = subprocess.check_output([env.get("RUSTC") or "rustc", "-vV"], env=env, text=True)
    print(info.rstrip(), flush=True)
    host, = (s.removeprefix("host: ") for s in info.splitlines() if s.startswith("host: "))
    triple = worker_target.select(host, target)
    cross = triple != host
    rustflags = []
    flags = ["--offline", "--locked", "--release", "-p", "mitsume-ggml", "--bin", WORKER]
    if cargo_cwd is not None:
        flags.extend(["--manifest-path", root / "src/Cargo.toml"])
    if json_messages:
        flags.append("--message-format=json-render-diagnostics")
    windows = triple.endswith("-windows-msvc")
    if cross or windows:
        flags.extend(["--target", triple])
        output /= triple
    if sysroot is not None:
        if not cross or not (sysroot / "lib/rustlib" / triple / "lib").is_dir():
            raise ValueError("Expected a sysroot for the requested cross target")
        rustflags.append("--sysroot=" + str(sysroot.resolve()))
    if windows:
        rustflags.append("-Clink-arg=advapi32.lib")
    if triple == worker_target.MAC_ARM and not (root / "src/third_party/kleidiai/kai").is_dir():
        raise ValueError("Use stage_macos.py to prepare pinned KleidiAI on Apple Silicon")
    macos = triple in (worker_target.MAC_ARM, worker_target.MAC_INTEL)
    if macos:
        env["MACOSX_DEPLOYMENT_TARGET"] = "12.0"
        env.pop("CARGO_BUILD_RUSTFLAGS", None)
        env.pop("CARGO_TARGET_AARCH64_APPLE_DARWIN_RUSTFLAGS", None)
        env.pop("CARGO_TARGET_X86_64_APPLE_DARWIN_RUSTFLAGS", None)
        worker_target.macos_blas(root / "src")
    if triple == worker_target.MAC_ARM:
        worker_target.macos_arm64(root / "src")
    linux = triple in worker_target.LINUX
    if linux:
        env.pop("CARGO_BUILD_RUSTFLAGS", None)
        rustflags.extend(linux_source_paths(root, env))
        env.pop("CARGO_TARGET_" + triple.upper().replace("-", "_") + "_RUSTFLAGS", None)
    if linux or macos or triple == worker_target.WIN_ARM:
        # Do not pass host CPU options to the portable CMake targets.
        for key in ("CC", "CXX", "CFLAGS", "CXXFLAGS", "CPPFLAGS", "ARCHFLAGS",
                    "CL", "_CL_", "LDFLAGS", "CMAKE_TOOLCHAIN_FILE", "CMAKE_GENERATOR",
                    "CMAKE_GENERATOR_PLATFORM", "CMAKE_GENERATOR_TOOLSET"):
            env.pop(key, None)
    if linux or triple in (worker_target.WIN_ARM, worker_target.MAC_INTEL):
        worker_target.build_bridge(root, host, triple, env, rustflags)
    # An explicit empty list also overrides target-cpu=native in Cargo config.
    if linux or macos or rustflags:
        env["CARGO_ENCODED_RUSTFLAGS"] = "\x1f".join(rustflags)

    def run(*args):
        subprocess.run(args, cwd=cargo_cwd or root / "src", env=env, check=True)

    run("cargo", "--version")
    run("cmake", "--version")
    run("cargo", "build", *flags)
    if cross:
        run("cargo", "test", "--no-run", *flags)
    else:
        run("cargo", "test", *flags, "--", "--include-ignored")
    return output / "release" / (WORKER + (".exe" if windows else ""))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", type=Path, required=True)
    parser.add_argument("--nano", type=Path, required=True)
    models = parser.add_mutually_exclusive_group()
    models.add_argument("--medium", type=Path)
    models.add_argument("--packed-medium", type=Path,
                        help="Reuse a verified Mozkey block-64 Medium directory")
    parser.add_argument("--target", choices=worker_target.TARGETS,
                        help="Rust triple. Cross builds link tests without executing them.")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--licenses", type=Path,
                        help="Write Windows redistribution notices to a new directory")
    parser.add_argument("--packed-medium-out", type=Path,
                        help="Create a new directory with the shared direct Q8 Medium bundle")
    args = parser.parse_args()
    medium = args.medium or args.packed_medium
    packed = bool(args.packed_medium_out or args.packed_medium)
    if args.packed_medium_out and (not args.medium or args.packed_medium_out.exists()):
        parser.error("Choose an original --medium and a new --packed-medium-out")
    if args.licenses and args.licenses.exists():
        parser.error("Choose a new licenses directory")
    if args.output.exists():
        parser.error("Choose a new output path")
    with tempfile.TemporaryDirectory(prefix="mw_") as tmp:
        root = Path(tmp).resolve()
        prepare(args.engine, args.nano, root, medium, packed=packed,
                prepacked=args.packed_medium is not None)
        binary = build(root, target=args.target)
        if args.licenses:
            source = root / "src"
            content = notices.render(source, ENGINE, GGML, NANO,
                                     MEDIUM if medium else None, packed=packed)
            args.licenses.mkdir()
            (args.licenses / notices.NAME).write_bytes(content)
            shutil.copyfile(source / "LICENSE", args.licenses / "mitsume-LICENSE.txt")
            shutil.copyfile(source / "third_party/ggml/LICENSE",
                            args.licenses / "ggml-LICENSE.txt")
        if args.packed_medium_out:
            shutil.copytree(root / "medium", args.packed_medium_out)
        with binary.open("rb") as src, args.output.open("xb") as dst:
            shutil.copyfileobj(src, dst)
        shutil.copymode(binary, args.output)


if __name__ == "__main__":
    main()
