# How to build Mozkey on Windows

<!-- disableFinding(LINK_RELATIVE_G3DOC) -->

[![Windows](https://github.com/koyasi777/mozkey/actions/workflows/windows.yaml/badge.svg)](https://github.com/koyasi777/mozkey/actions/workflows/windows.yaml)

This guide covers source builds of Mozkey, a fork of Mozc. For published
installers, see [Mozkey Releases](https://github.com/koyasi777/mozkey/releases).
The source build produces an MSI named `Mozc64.msi`; release asset names may
be different. See the [README](../README.md) for supported platforms and
installation instructions.

## Summary

Review the requirements below before running these commands in PowerShell
7.4 or later, from a parent directory in which to create the checkout.
The example builds for the host architecture and stops on errors. The Qt
command accepts the Qt OSS license; omit `--confirm_license` if you prefer
to review and accept the license interactively.

```powershell
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true

git clone https://github.com/koyasi777/mozkey.git
cd mozkey\src
$env:PYTHONUTF8 = '1'
$env:PYTHONIOENCODING = 'utf-8'
$env:ANDROID_NDK_HOME = ''

python build_tools/update_deps.py
dotnet tool run wix --version

Push-Location ..
try {
    .\tools\dictionary\prepare_daily_dictionary.ps1
    python tools/zenz_runtime/runtime_lock.py check
} finally {
    Pop-Location
}

python build_tools/build_qt.py --release --confirm_license
bazelisk build package --config oss_windows --config release_build
```

The built MSI is at `src/bazel-bin/win32/installer/Mozc64.msi`, relative to
the repository root. Building does not install it.

## Setup

### System requirements

Use 64-bit Windows 10 or later on an x64 or ARM64 host, with sufficient disk
space for dependency downloads, generated dictionaries, Qt, and Bazel output.
See [CI for Windows](https://github.com/koyasi777/mozkey/actions/workflows/windows.yaml)
for the Windows environments currently used by continuous builds.

### Software requirements

Install the following software before building:

*   [Git for Windows](https://git-scm.com/download/win), including Git Bash.
*   [PowerShell](https://learn.microsoft.com/powershell/scripting/install/installing-powershell-on-windows)
    7.4 or later for the commands in this guide.
*   [Visual Studio 2022](https://learn.microsoft.com/en-us/visualstudio/releases/2022/release-history)
    (Community or Build Tools) with the following components:
    *   Windows 11 SDK with the libraries for every architecture to be built.
    *   MSVC v143 - VS 2022 C++ x64/x86 build tools (Latest).
    *   MSVC v143 - VS 2022 C++ ARM64/ARM64EC build tools (Latest).
    *   C++ ATL for latest v143 build tools (x86 & x64).
    *   C++ ATL for latest v143 build tools (ARM64/ARM64EC).
    *   C++ CMake tools for Windows (or an available CMake installation).
*   Python 3.12 or later (`python` on `PATH`).
*   A .NET SDK with the runtime required by the WiX tool pinned in
    [dotnet-tools.json](../dotnet-tools.json). The `dotnet` command must be
    able to restore and run that tool; installing a newer SDK alone does not
    necessarily install the required runtime. Check the tool after restoring
    dependencies. If the pinned tool needs an out-of-support runtime, use an
    isolated development environment and track a toolchain upgrade separately;
    do not silently change the pin or force an unvalidated runtime roll-forward.
*   [Bazelisk](https://github.com/bazelbuild/bazelisk) on `PATH`. It selects
    the Bazel version pinned in [src/.bazeliskrc](../src/.bazeliskrc).

Visual Studio 2026 is also supported by the build scripts. When both VS 2022
and VS 2026 are installed, VS 2022 is preferred. Install the compiler and
ATL components appropriate for every architecture to be built. In particular,
do not omit ARM64/ARM64EC components for ARM64 or universal MSI builds.
An SDK version number alone does not establish that all required libraries
are installed. See Selecting a Windows SDK version below before cross-building.

A network connection is required for a fresh checkout and build dependency
and dictionary acquisition. This is separate from installed IME runtime
network policy. The Qt build locates CMake using the Visual Studio build
environment; it must be discoverable there, not necessarily in the initial
PowerShell PATH.

### Download the repository

Use a short checkout path without spaces or non-ASCII characters to avoid
path handling and path length problems in Windows build tools. Run from the
chosen parent directory. Use the same dedicated PowerShell 7.4+ session for
all steps, including these settings (they do not change persistent user or
system environment variables):

```powershell
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$env:PYTHONUTF8 = '1'
$env:PYTHONIOENCODING = 'utf-8'
$env:ANDROID_NDK_HOME = ''

git clone https://github.com/koyasi777/mozkey.git
cd mozkey\src
```

All subsequent command blocks start and finish in `src/`, including blocks
that temporarily enter the repository root. They assume the setup steps have
succeeded; do not continue after a failure. If you open a new shell, reapply
the session settings above and return to `src/`. Record the commit being
built (`git rev-parse HEAD`).

### Fetch build dependencies

From `src/`:

```powershell
python build_tools/update_deps.py
dotnet tool run wix --version
```

The WiX command checks that the restored local tool can actually start. If it
fails, inspect `dotnet --info` and `dotnet --list-runtimes`, and resolve the
SDK/runtime issue before proceeding.

This script downloads the pinned LLVM, MSYS2, Ninja, and Qt dependencies and
restores .NET tools. The exact archive URLs, versions, and checksums are
maintained in [update_deps.py](../src/build_tools/update_deps.py), and tool
versions in [dotnet-tools.json](../dotnet-tools.json). Use these files rather
than independently choosing dependency versions.

### Prepare the daily dictionary (required for builds and tests)

The checked-in Bazel configuration selects the `daily` dictionary profile.
Its generated dictionary files are not committed. A fresh checkout must
prepare them before building or running tests that depend on that profile.
Do this after fetching build dependencies so that the dictionary scripts can
also discover the local MSYS2 tools.

From `src/`, temporarily enter the repository root:

```powershell
Push-Location ..
try {
    .\tools\dictionary\prepare_daily_dictionary.ps1
} finally {
    Pop-Location
}
```

The script obtains and verifies pinned inputs, generates the dictionary files,
and selects the daily profile. Its Bash toolchain requires `rm`, `mv`, `cat`,
`bzip2`, `git`, and `python`; see the script's diagnostic output if discovery
fails. Do not proceed if preparation fails. See the [dictionary guide](../src/data/dictionary_koyasi/README.md)
for regeneration, `-SkipDownload` when the required inputs are already present,
and lightweight experimental profiles. Do not commit generated dictionaries
or unintended profile changes.

### Verify bundled Zenz runtime assets

The Windows package target uses the architecture-specific `llama-server.exe`
and the GGUF model in `src/win32/installer/zenz_runtime/`. Verify the checked-in
runtime contract before packaging. From `src/`:

```powershell
Push-Location ..
try {
    python tools/zenz_runtime/runtime_lock.py check
} finally {
    Pop-Location
}
```

This read-only check verifies pinned assets and lock consumers; it does not
install or execute the bundled runtime. Stop if it fails. Inspect the reported
mismatch and restore the correct assets from the intended source revision;
do not update the lock simply to make an unexpected binary pass.

See the [Windows Zenz runtime contract](../src/win32/installer/zenz_runtime/WINDOWS_ZENZ_RUNTIME_CONTRACT.md)
for the authoritative lock, architecture requirements, and release validation.
Do not substitute arbitrary runtime binaries or models.

## Build

### Build Qt

From `src/`:

```powershell
python build_tools/build_qt.py --release --confirm_license
```

Omit `--confirm_license` to review and accept the Qt license interactively.
Qt must be built for the target architecture (see Cross compilation below).
On Windows the Qt script resolves Visual Studio's build environments for host
and target before extracting Qt sources. It selects the SDK automatically by
default; use `--windows_sdk_version` to select an installed SDK for both.
`BAZEL_WINSDK_FULL_VERSION` alone does not select the Qt SDK. See Selecting a
Windows SDK version below if configuration fails.

### Build Mozkey

After completing Setup and building Qt, run from `src/`:

```powershell
bazelisk build package --config oss_windows --config release_build
```

`--config oss_windows` explicitly selects the open-source Windows build
configuration in [src/.bazelrc](../src/.bazelrc). On Windows it corresponds to
the automatically selected Windows configuration in the checked-in rc file.

### Locate and stage the MSI

The package target produces `bazel-bin/win32/installer/Mozc64.msi` under
`src/`. Copy it outside the Bazel output tree before installer testing:

```powershell
Push-Location ..
try {
    $source = 'src/bazel-bin/win32/installer/Mozc64.msi'
    $destination = 'dist/release/Mozc64_dev_test.msi'
    New-Item -ItemType Directory -Force dist/release | Out-Null
    if (Test-Path -LiteralPath $destination) {
        throw 'Choose a new MSI destination filename.'
    }
    Copy-Item -LiteralPath $source -Destination $destination
    $builtHash = (Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash
    $stagedHash = (Get-FileHash -LiteralPath $destination -Algorithm SHA256).Hash
    if ($builtHash -ne $stagedHash) {
        throw 'Staged MSI differs from build output.'
    }
    Get-FileHash -LiteralPath $destination -Algorithm SHA256
} finally {
    Pop-Location
}
```

Use a distinct output filename for each architecture or test build to avoid
confusing artifacts. If the destination already exists, choose a new filename.

### Install and uninstall (optional)

Source builds do not require installing Mozkey. Test installation on a
suitable development or test machine. Review the existing IME state and
back up important settings and user dictionaries first.

For a clean development installation, uninstall an existing Mozkey test build
if necessary and restart Windows before installing the staged MSI. For testing
an upgrade, keep the predecessor installed and use the normal MSI upgrade
path instead. Do not use forced `REINSTALL=ALL` as a substitute for either test.
See the [Windows Zenz runtime contract](../src/win32/installer/zenz_runtime/WINDOWS_ZENZ_RUNTIME_CONTRACT.md)
for release and lifecycle validation requirements.

From `src/`, open the staged installer when ready to install:

```powershell
$installer = Get-Item -LiteralPath ../dist/release/Mozc64_dev_test.msi
Invoke-Item -LiteralPath $installer.FullName
```

To uninstall, open Windows Settings > Apps > Installed apps (Apps & features
on older Windows versions) and select the installed Mozkey/Mozc product.
Verify the product identity before uninstalling; do not remove an unrelated IME.

### Cross compilation

By default, the MSI is built for the host CPU architecture. The commands
below explicitly select the target architecture. Complete Setup first, run
from `src/`, and stage each MSI before rebuilding for another target.
The Qt build script replaces its default source/build and installation
outputs as needed, so do not run different Qt target builds concurrently in
the same checkout. On an x64 host, build and stage the x64 and universal
packages before switching Qt to ARM64 if you need all three packages.

#### Build an x64 installer

```powershell
python build_tools/build_qt.py --release --confirm_license --target_arch=x64
bazelisk build package --config oss_windows --config release_build --platforms=//:windows-x86_64
```

#### Build an ARM64 installer

On an x64 host this is a cross-build: the Qt runtime libraries must be ARM64,
while the Qt host tools must be runnable on x64. Ensure that the SDK selected
by Visual Studio for `x64_arm64` contains the required ARM64 libraries before
running the Qt command. Setting only `BAZEL_WINSDK_FULL_VERSION` cannot fix a
Qt configuration failure.

```powershell
python build_tools/build_qt.py --release --confirm_license --target_arch=arm64
bazelisk build package --config oss_windows --config release_build --platforms=//:windows-arm64
```

#### Build a universal installer

```powershell
python build_tools/build_qt.py --release --confirm_license --target_arch=x64
bazelisk build package --config oss_windows --config release_build --platforms=//:windows-x86_64 --config win_universal_installer
```

The universal MSI is not a dual-native whole-product package. Use the
architecture-specific MSI for native x64 or ARM64 testing and deployment.
A cross-build does not establish native runtime or installation compatibility.
See the Windows Zenz runtime contract for the current architecture guarantees.

### Selecting a Windows SDK version

Qt and Bazel expose separate SDK selection options. For
example, a newer installed SDK may contain `dbghelp.lib` for x86 and x64 but
lack it for ARM64. Universal builds may then fail at an ARM64 link action
with `could not open 'dbghelp.lib'`, even though the ordinary x64 build works.

#### Bazel SDK override (optional)

When the automatically selected SDK lacks libraries for a target architecture,
select a complete installed SDK by setting `BAZEL_WINSDK_FULL_VERSION` before
running Bazel. For example, in PowerShell (use a version installed locally):

```powershell
$previousSdk = $env:BAZEL_WINSDK_FULL_VERSION
try {
    $env:BAZEL_WINSDK_FULL_VERSION = '10.0.26100.0'
    bazelisk build package --config oss_windows --config release_build --platforms=//:windows-x86_64 --config win_universal_installer
} finally {
    $env:BAZEL_WINSDK_FULL_VERSION = $previousSdk
}
```

This selects the SDK for the rules_cc C/C++ toolchain and the ARM64X TIP
forwarder. Other SDK discovery mechanisms are not affected. If specifying the
version using Bazel flags instead of the environment, set both `--repo_env` and
`--action_env` to the same `BAZEL_WINSDK_FULL_VERSION` value. Without an override,
the existing automatic selection is retained.

#### Qt SDK selection and troubleshooting

Use the Windows-only `--windows_sdk_version` option to request a full
installed SDK version for both Qt host tools and target libraries. Without
this option, Visual Studio selects the SDK as before. The script verifies
that both environments select the requested version before extracting Qt
sources. This verifies selection, not the presence of every library needed
by the Qt build. No SDK fallback is performed for an explicit request.

For example, from `src/` on an x64 host (use a complete SDK installed locally),
select the same version for Qt and the ARM64 Bazel package:

```powershell
$sdk = '10.0.26100.0'
$previousSdk = $env:BAZEL_WINSDK_FULL_VERSION
try {
    $env:BAZEL_WINSDK_FULL_VERSION = $sdk
    python build_tools/build_qt.py --release --confirm_license --target_arch=arm64 --windows_sdk_version=$sdk
    if ($LASTEXITCODE -ne 0) { throw 'Qt build failed.' }
    bazelisk build package --config oss_windows --config release_build --platforms=//:windows-arm64
    if ($LASTEXITCODE -ne 0) { throw 'Package build failed.' }
} finally {
    $env:BAZEL_WINSDK_FULL_VERSION = $previousSdk
}
```

The CLI option does not modify the Bazel environment, and the Bazel override
does not select the Qt SDK. On an x64 host, you can inspect the default ARM64
cross-build environment from `src/` without building Qt:

```powershell
python -B -c "import sys; sys.path.insert(0, 'build_tools'); from vs_util import get_vs_env_vars; e = {k.upper(): v for k, v in get_vs_env_vars('x64_arm64').items()}; print(e['WINDOWSSDKVERSION']); print(e['LIB'])"
```

If CMake's compiler check fails with `LNK1104` for `gdi32.lib` or another SDK
library, inspect the actual target architecture, selected SDK and `LIB`
paths. For example, check `Lib/<sdk-version>/um/arm64` under the selected
Windows Kits root. Confirm that the relevant SDK libraries exist and can be
resolved from that environment. Repair or complete the SDK installation, or
explicitly select a different complete installed SDK with
`--windows_sdk_version`. Then rerun the Qt command. Do not copy libraries
between SDK versions or disable CMake's
compiler checks. Preserve the original Qt failure log and CMake diagnostic
files before retrying: the script re-extracts Qt sources on a new invocation.

## Bazel command examples

### Bazel User Guide

*   [Build programs with Bazel](https://bazel.build/run/build)
*   [Commands and Options](https://bazel.build/docs/user-manual)
*   [Write bazelrc configuration files](https://bazel.build/run/bazelrc)

### Run all tests

Complete Setup, including daily dictionary preparation, before running tests.
The full test suite does not require installing the MSI. Some existing tests
may depend on local IME settings or user-profile state. Use a dedicated test
account or disposable VM rather than relying on a separate checkout alone to
isolate tests from your daily IME profile. From `src/`:

```powershell
bazelisk test ... --config oss_windows --build_tests_only -c dbg --test_output=errors
```

`...` selects targets under the current directory and its subdirectories.
The session settings above clear `ANDROID_NDK_HOME`, as the Windows CI does
for its Bazel commands. A successful build alone is not a substitute for
passing tests or installed-IME validation.

If a test times out, inspect its `test.log`, `test.xml`, and Bazel's final
status. A test framework reporting success internally is not sufficient if
Bazel reports a timeout or nonzero exit. For diagnosis, rerun the affected
targets individually with `--jobs=1 --local_test_jobs=1 --nocache_test_results`
before changing timeout limits. Keep an individual diagnostic result separate
from a full-suite result.

If endpoint protection flags a generated executable, stop and inspect the
build log and security event. Do not assume it is a false positive, disable
protection, or restore and execute a quarantined file just to complete the
suite. Resolve the detection with the security vendor before rerunning the
affected target.

## Build with GitHub Actions

[The Windows workflow](../.github/workflows/windows.yaml) runs on pushes and
prepares the daily dictionary before the dependent build and test jobs. To
build in your own fork, enable GitHub Actions there if necessary and push a
commit. Open the Actions tab, inspect the relevant successful build job, and
download its artifact while it is retained.

The current package jobs publish architecture-specific artifacts named
`Mozc64_x64.msi`, `Mozc64_arm64.msi`, and `Mozc64_universal.msi`. The names of
the contained MSI files may differ from the artifact names. Other artifacts
may be diagnostic or validation-only and are not release installers.

For builds from this repository, see [CI for Windows](https://github.com/koyasi777/mozkey/actions/workflows/windows.yaml).
Check the source commit, job, architecture, and SHA-256 of any artifact before
using it. CI artifacts are not equivalent to published releases. For ordinary
installation, use [Mozkey Releases](https://github.com/koyasi777/mozkey/releases).
Mozkey is not an official Google product.

## Historical GYP build (upstream only)

GYP is deprecated and no longer supported. The [historical upstream Mozc guide](https://github.com/google/mozc/blob/3.33.6089/docs/build_mozc_in_windows.md)
is provided for reference only, not as a Mozkey build procedure.
