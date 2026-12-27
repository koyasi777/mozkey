# Copyright 2026 Mozkey contributors
# SPDX-License-Identifier: BSD-3-Clause

"""Target settings for an exported, pinned mitsume-ggml tree."""

import os
from pathlib import Path
import shutil
import subprocess

WIN_X64 = "x86_64-pc-windows-msvc"
WIN_ARM = "aarch64-pc-windows-msvc"
MAC_ARM = "aarch64-apple-darwin"
MAC_INTEL = "x86_64-apple-darwin"
TARGETS = (WIN_X64, WIN_ARM, MAC_ARM, MAC_INTEL)


def select(host, target):
    if ("-windows-" in host or host.endswith("-apple-darwin")) and host not in TARGETS:
        raise ValueError(f"Unsupported Rust host for Mitsume: {host}")
    if target is None or target == host:
        return host
    if (host, target) not in ((WIN_X64, WIN_ARM), (MAC_ARM, MAC_INTEL)):
        raise ValueError(f"Unsupported Mitsume cross build: {host} -> {target}")
    return target


def replace_once(path, *changes):
    text = path.read_text(encoding="utf-8")
    for old, new in changes:
        if text.count(old) != 1:
            raise ValueError(f"Review the pinned worker adapter for {path.name}")
        text = text.replace(old, new)
    path.write_text(text, encoding="utf-8", newline="\n")


def macos_arm64(src):
    # Keep ggml's CPU backend independent of the build host. KleidiAI
    # kernels remain separate, including the runtime-selected SME2 path.
    replace_once(src / "crates/mitsume-ggml/cpp/CMakeLists.txt", (
        'set(GGML_NATIVE ON CACHE BOOL "" FORCE)',
        'set(GGML_NATIVE OFF CACHE BOOL "" FORCE)\n'
        'set(GGML_CPU_ARM_ARCH "armv8.2-a+fp16+dotprod" CACHE STRING "" FORCE)\n'
        'set(GGML_CPU_REPACK ON CACHE BOOL "" FORCE)',
    ))


def macos_blas(src):
    # Use the Accelerate ABI available on macOS 12. Defining a macro to
    # zero still selects the new ABI in headers which check #ifdef.
    flag = "#ifndef ACCELERATE_NEW_LAPACK\n#define ACCELERATE_NEW_LAPACK\n#endif\n"
    for name in ("cpu_kernels.hpp", "ggml_common.hpp"):
        replace_once(src / "crates/mitsume-ggml/cpp" / name, (flag, ""))
    ggml = src / "third_party/ggml/src"
    for folder, prefix in (
        ("ggml-blas", "        add_compile_definitions("),
        ("ggml-cpu", "            target_compile_definitions(${GGML_CPU_NAME} PRIVATE "),
    ):
        replace_once(ggml / folder / "CMakeLists.txt",
                     (prefix + "ACCELERATE_NEW_LAPACK)\n", ""),
                     (prefix + "ACCELERATE_LAPACK_ILP64)\n", ""))


def arm64_msvc(env, host, tools, flags):
    # Use the active Developer Prompt's SDK and VC installation. Only the
    # CMake subprocess and target rustc invocations use the ARM64 paths.
    native = "arm64" if host == WIN_ARM else "x64"
    if env.get("VSCMD_ARG_TGT_ARCH", "").lower() != native:
        raise ValueError(f"Use a native {native} Visual Studio Developer Prompt")
    vc = Path(env["VCTOOLSINSTALLDIR"])
    sdk = Path(env["WINDOWSSDKDIR"])
    version = env["WINDOWSSDKVERSION"].strip("\\/")
    binaries = vc / "bin" / ("Host" + native) / "arm64"
    libs = [vc / "lib/arm64", sdk / "Lib" / version / "ucrt/arm64",
            sdk / "Lib" / version / "um/arm64"]
    for directory, name in zip(libs, ("vcruntime.lib", "ucrt.lib", "kernel32.lib")):
        if not (directory / name).is_file():
            raise ValueError(f"Missing ARM64 library: {directory / name}")
    clang = Path(env["VSINSTALLDIR"]) / "VC/Tools/Llvm" / native / "bin/clang-cl.exe"
    if not clang.is_file():
        clang = shutil.which("clang-cl.exe", path=env["PATH"])
    linker = binaries / "link.exe"
    if not clang or not linker.is_file() or not (binaries / "lib.exe").is_file():
        raise ValueError("ARM64 MSVC tools and clang-cl required")
    tools.update(CMAKE_SYSTEM_NAME="Windows", CMAKE_SYSTEM_PROCESSOR="ARM64",
                 CMAKE_LINKER=linker, CMAKE_AR=binaries / "lib.exe")
    for name, key in (("rc", "CMAKE_RC_COMPILER"), ("mt", "CMAKE_MT")):
        tool = sdk / "bin" / version / native / (name + ".exe")
        if tool.is_file():
            tools[key] = tool
    for lang in ("C", "CXX"):
        tools[f"CMAKE_{lang}_COMPILER"] = clang
        tools[f"CMAKE_{lang}_COMPILER_TARGET"] = WIN_ARM
        # Do not require unrelated desktop import libraries for CMake probes.
        tools[f"CMAKE_{lang}_STANDARD_LIBRARIES"] = "kernel32.lib"
    env["CARGO_TARGET_AARCH64_PC_WINDOWS_MSVC_LINKER"] = str(linker)
    flags.extend("-Lnative=" + str(path) for path in libs)
    flags.append("-Clink-arg=/MACHINE:ARM64")
    return dict(env, LIB=os.pathsep.join(map(str, libs)),
                PATH=str(binaries) + os.pathsep + env["PATH"])


def build_bridge(root, host, target, env, flags):
    # Build in a short directory, independent of Cargo's OUT_DIR layout.
    # Preserve the link directives of the pinned build.rs.
    crate = root / "src/crates/mitsume-ggml"
    cpp = crate / "cpp"
    base = root / "bridge"
    replace_once(cpp / "CMakeLists.txt", *(
        (f'set(GGML_{key} ON CACHE BOOL "" FORCE)',
         f'set(GGML_{key} OFF CACHE BOOL "" FORCE)')
        for key in ("NATIVE", "CPU_KLEIDIAI")))
    tools = {"CMAKE_TRY_COMPILE_CONFIGURATION": "Release"}
    options = dict(CMAKE_BUILD_TYPE="Release", CMAKE_EXPORT_COMPILE_COMMANDS="ON",
                   FETCHCONTENT_FULLY_DISCONNECTED="ON", GGML_CPU_REPACK="ON")
    # Turning off GGML_NATIVE alone can enable extra ISA flags on native Intel.
    disabled = ("NATIVE CPU_KLEIDIAI CPU_ALL_VARIANTS CCACHE OPENMP METAL CUDA VULKAN "
                "BACKEND_DL SSE42 AVX AVX_VNNI AVX2 BMI2 AVX512 AVX512_VBMI "
                "AVX512_VNNI AVX512_BF16 FMA F16C AMX_TILE AMX_INT8 AMX_BF16")
    options.update(("GGML_" + name, "OFF") for name in disabled.split())
    cmake_env = env
    if target == WIN_ARM:
        cmake_env = arm64_msvc(env, host, tools, flags)
        options.update(GGML_BLAS="OFF", GGML_ACCELERATE="OFF")
    elif target == MAC_INTEL:
        sdk = subprocess.check_output(
            ["xcrun", "--sdk", "macosx", "--show-sdk-path"], text=True, env=env).strip()
        tools.update(CMAKE_SYSTEM_NAME="Darwin", CMAKE_SYSTEM_PROCESSOR="x86_64",
                     CMAKE_OSX_ARCHITECTURES="x86_64", CMAKE_OSX_SYSROOT=sdk,
                     CMAKE_OSX_DEPLOYMENT_TARGET="12.0", CMAKE_C_COMPILER="/usr/bin/clang",
                     CMAKE_CXX_COMPILER="/usr/bin/clang++")
        options.update(GGML_BLAS="ON", GGML_BLAS_VENDOR="Apple", GGML_ACCELERATE="ON")
        env.update(SDKROOT=sdk, CARGO_TARGET_X86_64_APPLE_DARWIN_LINKER="/usr/bin/clang")
    else:
        raise ValueError(f"Unexpected portable target: {target}")
    # Compiler detection runs in nested try_compile projects too.
    config = root / "target.cmake"
    with config.open("x", encoding="utf-8", newline="\n") as out:
        for key, value in tools.items():
            value = str(value).replace("\\", "/")
            if any(c in value for c in '\n\r";$'):
                raise ValueError(f"Invalid CMake value for {key}")
            cache = ' CACHE STRING ""' if key.endswith("_STANDARD_LIBRARIES") else ""
            if key.startswith("CMAKE_OSX_"):
                cache = ' CACHE STRING "" FORCE'
            print(f'set({key} "{value}"{cache})', file=out)
    options["CMAKE_TOOLCHAIN_FILE"] = config.as_posix()
    generator = "Ninja" if target == WIN_ARM or shutil.which("ninja") else "Unix Makefiles"
    subprocess.run(["cmake", "-S", cpp, "-B", base, "-G", generator,
                    *(f"-D{k}={v}" for k, v in options.items())], env=cmake_env, check=True)
    subprocess.run(["cmake", "--build", base, "--target", "mitsume_ggml_bridge",
                    "--parallel", env.get("CMAKE_BUILD_PARALLEL_LEVEL") or str(os.cpu_count() or 1)],
                   env=cmake_env, check=True)
    script = crate / "build.rs"
    text = script.read_text(encoding="utf-8")
    start = '    let mut cfg = Command::new("cmake");'
    end = '    // Search paths for static libs'
    if text.count(start) != 1 or text.count(end) != 1 or text.index(start) >= text.index(end):
        raise ValueError("Review upstream CMake invocation")
    replace_once(script, ("use std::process::Command;\n", ""),
                 ('    let out_dir = PathBuf::from(env::var("OUT_DIR").unwrap());\n', ""),
                 ('    let build_dir = out_dir.join("cmake_build");',
                  '    // Modified by Mozkey contributors. Reuse the target CPU bridge.\n'
                  '    let build_dir = PathBuf::from(env::var_os("MOZKEY_BRIDGE").unwrap());'),
                 (text[text.index(start):text.index(end)], ""))
    env["MOZKEY_BRIDGE"] = str(base)
