# Copyright 2026 Mozkey contributors
# SPDX-License-Identifier: BSD-3-Clause

"""Inspect and exercise the signed inner payload of a local development PKG."""

import argparse
import os
from pathlib import Path
import platform
import plistlib
import re
import subprocess
import tempfile
import xml.etree.ElementTree as ET

from stage_macos import STAGE, digest, mw, require, validate_assets

INSTALLED_APP = Path("/Library/Input Methods/Mozc.app")
AI_MODEL = "models/nagamochi-v1-stage2-Q5_K_M.gguf"
AI_NOTICE = "licenses/nagamochi-v1-stage2-gguf.txt"


def one(root, pattern):
    matches = list(root.rglob(pattern))
    require(len(matches) == 1, f"Expected one {pattern}, got {len(matches)}")
    return matches[0]


def architectures(binary):
    return subprocess.check_output(["/usr/bin/lipo", "-archs", str(binary)], text=True).split()


def identity(binary):
    # Signing can change bytes and lipo may reorder slices. Compare by CPU.
    cpus = sorted(architectures(binary))
    require(cpus in (["arm64"], ["x86_64"], ["arm64", "x86_64"]) and
            platform.machine() in cpus, f"Unexpected worker architectures: {cpus}")
    uuids = {}
    for cpu in cpus:
        commands = subprocess.check_output(
            ["/usr/bin/otool", "-arch", cpu, "-l", str(binary)], text=True)
        found = re.findall(r"^\s*uuid ([0-9a-fA-F-]{36})$", commands, re.M)
        require(len(found) == 1, f"Expected one Mach-O UUID for {cpu}")
        uuids[cpu] = found[0]
    return uuids


def verify_worker(worker):
    actual = identity(worker)
    require(actual == identity(STAGE / mw.WORKER), "Worker architecture or link identity mismatch")
    for cpu in actual:
        dependencies = subprocess.check_output(
            ["/usr/bin/otool", "-arch", cpu, "-L", str(worker)], text=True).splitlines()[1:]
        require(dependencies and all(line.strip().startswith(("/usr/lib/", "/System/Library/"))
                                     for line in dependencies),
                f"Unexpected worker dependencies for {cpu}")
    return set(actual)


def signature(path):
    subprocess.run(["/usr/bin/codesign", "--verify", "--strict", "--deep",
                    "--all-architectures", str(path)],
                   check=True)


def verify_ai_runtime(root, enabled, cpus):
    # The existing --zenz switch and bundle directory remain compatible.
    models = root / "models"
    expected = [root / AI_MODEL] if enabled else []
    require((list(models.iterdir()) if models.is_dir() else []) == expected,
            "Unexpected AI model inventory")
    require(not any((root / "licenses").glob("zenz-v*-gguf.txt")),
            "Legacy Zenz model notice")
    for name in ("llama-server", "BUILD-CONTRACT.txt"):
        require((root / name).is_file() == enabled, f"Unexpected AI payload: {name}")
    if not enabled:
        return
    for name in (AI_MODEL, AI_NOTICE, "BUILD-CONTRACT.txt"):
        path = root / name
        require(path.is_file() and not path.is_symlink() and
                digest(path) == digest(STAGE.parent / "zenz_runtime" / name),
                f"Unexpected nagamochi asset: {name}")
    for name in ("llama-server", "mozc_zenz_scorer", "mozc_zenz_guard"):
        require(cpus.issubset(architectures(root / name)), f"Missing AI slice: {name}")
        signature(root / name)


def verify_runtime(runtime, medium):
    layout = {mw.WORKER, "nano", "licenses"}
    if medium:
        layout.add("medium")
    require(not runtime.is_symlink() and {p.name for p in runtime.iterdir()} ==
            layout, "Unexpected runtime layout")
    worker = runtime / mw.WORKER
    require(not worker.is_symlink() and worker.is_file() and worker.stat().st_mode & 0o111,
            "Worker is not an executable file")
    cpus = verify_worker(worker)
    validate_assets(runtime, medium=medium, universal=len(cpus) == 2)
    return cpus


def inspect_package(expanded, probe, zenz, medium=False):
    arch = platform.machine()
    app = one(expanded, "Mozc.app")
    require(app.parts[-3:] == ("Library", "Input Methods", "Mozc.app"), "Unexpected app path")
    options = ET.parse(one(expanded, "Distribution")).findall(".//options")
    preinstall = one(expanded, "preinstall").read_text(encoding="utf-8")
    with (app / "Contents/Info.plist").open("rb") as stream:
        info = plistlib.load(stream)
    version = info["CFBundleVersion"]
    require(re.fullmatch(r"1[0-9]{2}\.[0-9]{1,2}\.[0-9]{1,2}", version) and
            info["CFBundleIdentifier"] == "org.mozc.inputmethod.Japanese",
            "Unexpected application identity")
    package = ET.parse(one(expanded, "PackageInfo")).getroot()
    require(package.get("identifier") == "org.mozc.pkg.JapaneseInput" and
            package.get("version") == version, "Package receipt version mismatch")
    require(f"_mozkey_target='{version}'" in preinstall and
            "downgrade refused" in preinstall and "NOT INSTALLABLE" not in preinstall,
            "Expected the versioned installable preflight")
    resources = app / "Contents/Resources"
    runtime = resources / "MitsumeRuntime"
    cpus = verify_runtime(runtime, medium)
    worker = runtime / mw.WORKER
    slices = ",".join(sorted(cpus))
    require(len(options) == 1 and options[0].get("hostArchitectures") == slices,
            "Package host architecture mismatch")
    for binary in (app / "Contents/MacOS/Mozc",
                   resources / "MozcConverter.app/Contents/MacOS/MozcConverter",
                   resources / "ConfigDialog.app/Contents/MacOS/ConfigDialog"):
        require(cpus.issubset(architectures(binary)), f"Missing application slice: {binary}")
    signature(worker)
    signature(app)
    verify_ai_runtime(resources / "ZenzRuntime", zenz, cpus)
    # The test binary calls the same C++ spawn, framing and request validator
    # as MozcConverter. No connection to a running input method is needed.
    subprocess.run([str(probe), str(worker), str(runtime / "nano")], timeout=15, check=True)
    if medium:
        subprocess.run([str(probe), str(worker), str(runtime / "medium"), "--medium"],
                       timeout=15, check=True)
    print(f"MACOS_MITSUME_PACKAGE=PASS Arch={arch} Version={version} Zenz={zenz}")
    print(f"WorkerSlices={slices}")
    print(f"PackagedWorkerSHA256={digest(worker)}")


def converter_child(resources, pids, image):
    """Match the actual converter and worker paths, excluding test probes."""
    converter = resources / "MozcConverter.app/Contents/MacOS/MozcConverter"
    worker = resources / "MitsumeRuntime" / mw.WORKER
    for parent in pids("-x", "MozcConverter"):
        if image(parent) != converter:
            continue
        if any(image(child) == worker for child in pids("-P", str(parent))):
            return True
    return False


def observe_converter(resources):
    # Snapshot before the separate probe. Do not request command lines,
    # input data, environment variables or a list of unrelated processes.
    import ctypes

    def pids(*args):
        result = subprocess.run(["/usr/bin/pgrep", "-u", str(os.getuid()), *args],
                                stdout=subprocess.PIPE, text=True, timeout=3)
        if result.returncode not in (0, 1):
            result.check_returncode()
        return [int(pid) for pid in result.stdout.split()]

    try:
        path = ctypes.CDLL("/usr/lib/libproc.dylib").proc_pidpath
        path.argtypes = (ctypes.c_int, ctypes.c_void_p, ctypes.c_uint32)
        path.restype = ctypes.c_int

        def image(pid):
            buf = ctypes.create_string_buffer(4096)
            if path(pid, buf, len(buf)) > 0:
                return Path(os.fsdecode(buf.value))
            return None

        found = converter_child(resources, pids, image)
        return "OBSERVED" if found else "NOT_OBSERVED"
    except (OSError, AttributeError, subprocess.SubprocessError, ValueError):
        return "UNAVAILABLE"


def inspect_installed(probe, medium=False):
    # Invoke the production path/ownership validator in the test binary. It
    # does not send key events to a user's live IME or read configuration.
    app = INSTALLED_APP
    runtime = app / "Contents/Resources/MitsumeRuntime"
    verify_runtime(runtime, medium)
    signature(runtime / mw.WORKER)
    signature(app)
    print("LIVE_CONVERTER_CHILD=" + observe_converter(runtime.parent), flush=True)
    subprocess.run([str(probe), "--installed"], timeout=15, check=True)
    if medium:
        subprocess.run([str(probe), "--installed", "--medium"], timeout=15, check=True)
    print("INSTALLED_MACOS_MITSUME=PASS")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("pkg", type=Path, nargs="?")
    parser.add_argument("--installed", action="store_true")
    parser.add_argument("probe", type=Path)
    parser.add_argument("--zenz", action="store_true")
    parser.add_argument("--medium", action="store_true")
    args = parser.parse_args()
    if args.installed:
        if args.pkg or args.zenz:
            parser.error("--installed accepts a probe path and optional --medium")
        inspect_installed(args.probe.resolve(), args.medium)
        return
    if not args.pkg:
        parser.error("PKG path is required")
    with tempfile.TemporaryDirectory(prefix="mozkey-pkg-") as temp:
        expanded = Path(temp).resolve() / "expanded"
        subprocess.run(["/usr/sbin/pkgutil", "--expand-full", str(args.pkg), str(expanded)],
                       check=True)
        inspect_package(expanded, args.probe.resolve(), args.zenz, args.medium)
    print(f"PackageSHA256={digest(args.pkg)}")


if __name__ == "__main__":
    main()
