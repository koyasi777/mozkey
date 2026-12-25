# Copyright 2026 Mozkey contributors
# SPDX-License-Identifier: BSD-3-Clause

"""Prepare a host-native, dictionary-free Mitsume worker for an OSS macOS build."""

import argparse
import hashlib
import os
from pathlib import Path
import platform
import shutil
import subprocess
import tempfile

import build_worker as mw
import notices

STAGE = mw.TOOLS.parents[1] / "src/mac/installer/mitsume_runtime"
# ggml at 4b326040 selects KleidiAI v1.32.0 on Apple Silicon.
KLEIDIAI = notices.KLEIDIAI
LICENSES = {
    "mitsume-engine-LICENSE.txt": mw.NANO_FILES["LICENSE"],
    "ggml-LICENSE.txt": "94f29bbed6a22c35b992c5c6ebf0e7c92f13b836b90f36f461c9cf2f0f1d010d",
}
if platform.machine() == "arm64":
    LICENSES.update({
        "kleidiai-Apache-2.0.txt": "074e6e32c86a4c0ef8b3ed25b721ca23aca83df277cd88106ef7177c354615ff",
        "kleidiai-BSD-3-Clause.txt": "5a93d5831e1297ab10fe643e1a631e83be392896da14ee2951285a79012df69d",
    })


def digest(path):
    with path.open("rb") as src:
        sha = hashlib.sha256()
        for chunk in iter(lambda: src.read(1024 * 1024), b""):
            sha.update(chunk)
    return sha.hexdigest()


def require(condition, message):
    if not condition:
        raise ValueError(message)


def git_input(repo, project, commit, offline):
    if not (repo / ".git").is_dir():
        require(not offline and not repo.exists(), f"Missing Git cache: {repo}")
        subprocess.run(["git", "init", "-q", str(repo)], check=True)
    git = ["git", "--no-replace-objects", "-C", str(repo)]
    exists = [*git, "cat-file", "-e", commit + "^{commit}"]
    if subprocess.run(exists, stderr=subprocess.DEVNULL).returncode:
        require(not offline, f"Missing {project} commit {commit}")
        subprocess.run([*git, "fetch", "--no-tags", "--depth=1",
                        f"https://github.com/{project}.git", commit], check=True)
        subprocess.run(exists, check=True)


def nano_inputs(directory, offline):
    directory.mkdir(parents=True, exist_ok=True)
    for name, expected in mw.NANO_FILES.items():
        path = directory / name
        if not path.exists():
            require(not offline, f"Missing model input: {name}")
            url = f"https://huggingface.co/sizumita/mitsume-v1-nano/resolve/{mw.NANO}/{name}"
            with tempfile.TemporaryDirectory(dir=directory) as tmp:
                download = Path(tmp) / name
                subprocess.run(["/usr/bin/curl", "-q", "-fsSL", "--proto", "=https",
                                "--proto-redir", "=https", "--retry", "3",
                                "--connect-timeout", "20", "--max-time", "300",
                                "-o", str(download), url], check=True)
                require(digest(download) == expected, f"Unexpected download: {name}")
                download.replace(path)
        require(not path.is_symlink() and digest(path) == expected,
                f"Unexpected cached Nano file: {path}")


def prepare_kleidiai(source, cache, offline):
    # Cargo's --offline does not cover CMake FetchContent. Keep upstream
    # CPU selection, using the matching source from a verified Git object.
    repo = cache / "kleidiai"
    git_input(repo, "ARM-software/kleidiai", KLEIDIAI, offline)
    mw.export(repo, KLEIDIAI, source / "third_party/kleidiai")
    cmake = source / "crates/mitsume-ggml/cpp/CMakeLists.txt"
    original = cmake.read_text(encoding="utf-8")
    anchor = 'add_subdirectory("${MITSUME_ENGINE_ROOT}/third_party/ggml"'
    require(original.count(anchor) == 1, "Unexpected upstream ggml integration")
    local = ('# Modified by Mozkey contributors: use a pinned local KleidiAI copy.\n'
             'set(FETCHCONTENT_SOURCE_DIR_KLEIDIAI '
             '"${MITSUME_ENGINE_ROOT}/third_party/kleidiai" CACHE PATH "" FORCE)\n'
             'set(FETCHCONTENT_FULLY_DISCONNECTED ON CACHE BOOL "" FORCE)\n')
    cmake.write_text(original.replace(anchor, local + anchor), encoding="utf-8")


def validate_assets(runtime, notice_hash=None, medium=False):
    if notice_hash is None:
        notice_hash = digest(STAGE / "licenses" / notices.NAME)
    licenses = {**LICENSES, notices.NAME: notice_hash}
    groups = {"nano": mw.NANO_FILES, "licenses": licenses}
    if medium:
        groups["medium"] = mw.MEDIUM_FILES
    for folder, hashes in groups.items():
        parent = runtime / folder
        require(not parent.is_symlink() and set(p.name for p in parent.iterdir()) == set(hashes),
                f"Unexpected {folder} contents")
        for name, expected in hashes.items():
            path = parent / name
            require(not path.is_symlink() and path.is_file() and digest(path) == expected,
                    f"Identity mismatch: {path}")


def stage(cache, offline, medium=None):
    arch = platform.machine()
    require(platform.system() == "Darwin" and arch in {"arm64", "x86_64"}, "Run natively on macOS")
    require(subprocess.getoutput("/usr/sbin/sysctl -in sysctl.proc_translated").strip() != "1",
            "Use a native Terminal, not Rosetta")
    host = subprocess.check_output(["rustc", "-vV"], text=True)
    triple = ("aarch64" if arch == "arm64" else arch) + "-apple-darwin"
    require(f"host: {triple}" in host.splitlines(), f"Native Rust host required: {triple}")
    cache.mkdir(parents=True, exist_ok=True)
    engine = cache / "engine"
    nano = cache / mw.NANO
    git_input(engine, "sizumita/mitsume-engine", mw.ENGINE, offline)
    git_input(engine / "third_party/ggml", "ggml-org/ggml", mw.GGML, offline)
    nano_inputs(nano, offline)

    with tempfile.TemporaryDirectory(prefix="mozkey-nano-") as tmp:
        root = Path(tmp).resolve()
        mw.prepare(engine, nano, root, medium)
        src = root / "src"
        if arch == "arm64":
            prepare_kleidiai(src, cache, offline)
        if not offline:
            subprocess.run(["cargo", "fetch", "--locked", "--target", triple],
                           cwd=src, check=True)
        os.environ["MACOSX_DEPLOYMENT_TARGET"] = "12.0"
        binary = mw.build(root)
        require(subprocess.check_output(["/usr/bin/lipo", "-archs", str(binary)],
                                        text=True).strip() == arch, "Wrong Worker architecture")
        licenses = root / "licenses"
        licenses.mkdir()
        shutil.copyfile(src / "LICENSE", licenses / "mitsume-engine-LICENSE.txt")
        shutil.copyfile(src / "third_party/ggml/LICENSE", licenses / "ggml-LICENSE.txt")
        if arch == "arm64":
            for name in ("Apache-2.0.txt", "BSD-3-Clause.txt"):
                shutil.copyfile(src / "third_party/kleidiai/LICENSES" / name,
                                licenses / ("kleidiai-" + name))
        content = notices.render(src, mw.ENGINE, mw.GGML, mw.NANO,
                                 mw.MEDIUM if medium else None)
        notice_hash = hashlib.sha256(content).hexdigest()
        (licenses / notices.NAME).write_bytes(content)
        validate_assets(root, notice_hash, bool(medium))
        folders = ["nano", "licenses"] + (["medium"] if medium else [])
        # Files are individually replaced only after both Rust tests pass.
        # The executable is the last file published.
        for folder in folders:
            dest = STAGE / folder
            require(not dest.is_symlink(), f"Invalid staging path: {dest}")
            dest.mkdir(exist_ok=True)
            dest.chmod(0o755)
        with tempfile.TemporaryDirectory(dir=STAGE) as temp:
            for folder in folders:
                for path in (root / folder).iterdir():
                    output = Path(temp) / path.name
                    shutil.copyfile(path, output)
                    output.chmod(0o644)
                    output.replace(STAGE / folder / path.name)
            validate_assets(STAGE, notice_hash, bool(medium))
            output = Path(temp) / mw.WORKER
            shutil.copyfile(binary, output)
            output.chmod(0o755)
            output.replace(STAGE / mw.WORKER)
        print(f"STAGED_MITSUME={arch} WorkerSHA256={digest(binary)}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cache", type=Path,
                        default=Path.home() / "Library/Caches/mozkey-mitsume-inputs")
    parser.add_argument("--offline", action="store_true",
                        help="Require pre-populated Git, model and Cargo caches")
    parser.add_argument("--medium", type=Path, help="Local pinned Medium model directory")
    args = parser.parse_args()
    stage(args.cache.resolve(), args.offline, args.medium)
