# Mozkey nagamochi llama.cpp runtime lock

Windows and macOS use the model, patches and platform-specific runtime pins
in `src/zenz_runtime/llama_runtime.lock.json`. The development target is
llama.cpp v0.7.0 on both systems. Keep the locked server versions and
existing packaging directories. Linux still uses its older model and scorer.

## Stage the GGUF

Run at the repository root in an isolated development worktree. The download
option explicitly permits a build-time request to the pinned Hugging Face
revision. Supply an existing file instead for an offline build.

```sh
python tools/zenz_runtime/stage_nagamochi.py --download
# Or
python tools/zenz_runtime/stage_nagamochi.py --source /path/to/model-Q5_K_M.gguf
```

The staging tool checks the byte length, SHA-256 and GGUF architecture before
publishing to the ignored Windows model location. It will reuse a verified
file and refuse to overwrite a different file. A run without options only
verifies that location. The installed IME does not fetch any assets.

On macOS, pass the verified file to the existing Universal builder or let
that builder obtain the same pinned model. The separately built Universal
server and build contract must also be staged. See
[macOS packaging](../../src/mac/installer/zenz_runtime/README.md).

```sh
export MOZKEY_ZENZ_MODEL_SOURCE="$PWD/src/win32/installer/zenz_runtime/models/nagamochi-v1-stage2-Q5_K_M.gguf"
runtime="$(mktemp -d)"
zsh -f src/mac/installer/zenz_runtime/build_universal_runtime.zsh "$runtime"
zsh -f src/mac/installer/zenz_runtime/stage_runtime_assets.zsh "$runtime"
```

Before testing an IME, run the integrity checks below and
`python -B tools/zenz_runtime/probe_nagamochi.py` on the native platform.
The probe exercises the isolated server. Also test the scorer, package and
full input path independently. Never mix the version 1 scorer with version 2
history requests.

## Read-only integrity audit

```powershell
python tools/zenz_runtime/runtime_lock.py check
python -m unittest discover -s tools/zenz_runtime -p 'test_*.py' -v
```

The check verifies the tracked Windows x64/ARM64 executable hashes and PE
architectures, staged model hash, tracked tokenizer and dual-liveness patches,
and the current pinned versions/hashes in Windows CI, Windows lifecycle audit,
Windows contract and notices, and three macOS build/staging/package scripts plus
macOS source README.  It is **read-only**, runs on any Python 3.10+ system, and
needs no external packages.

## Updating llama.cpp in a future change

1. Use a **new branch** and audit an exact upstream release tag/40-character
   commit, security fixes, required tokenizer/dual-liveness patches, license and
   new CMake/build compatibility.  Preserve historic test fixtures and installer
   predecessor identity.  Never use moving `HEAD` as a release pin.
2. Build Windows x64/ARM64 candidates separately, check native architecture,
   imports and CRT requirements, compare model outputs and latency against the
   tracked version; run macOS universal/liveness tests when updating macOS.
   Only after these succeed, stage the tested binaries through a guarded process.
3. Change the **current platform's** upstream and candidate hash entries in
   `src/zenz_runtime/llama_runtime.lock.json`.  Keep the unchanged platform's
   upstream pin intact.  Recompute patched-source hashes from the exact target
   commit and named patches; do not infer them from earlier commits.
4. Preview the pinned-text updates (does not write):

   ```powershell
   python tools/zenz_runtime/runtime_lock.py sync --diff
   ```

   If correct, apply **only the controlled current-pin replacements**:

   ```powershell
   python tools/zenz_runtime/runtime_lock.py sync --write --diff
   python tools/zenz_runtime/runtime_lock.py check
   ```

   A candidate-executable or patch hash mismatch aborts before any replacement.
   On sync, the listed pinned assignment values, source identity lines, and
   selected provenance fields are mechanically synchronized.  Historical
   `$ExpectedBaselineLlamaSha` and `UpgradeCode` are not touched.
5. **Manually review and update** release-specific documentation and quality/
   performance narratives, especially `WINDOWS_ZENZ_RUNTIME_CONTRACT.md`,
   `THIRD_PARTY_NOTICES.md`, macOS README and notices.  The sync tool updates
   only explicitly recognized current pins, **not prose or test claims**.  A
   different upstream release requires new measurements and license review;
   copying previous semantic/installed-package claims would be incorrect.
6. Run the check and tests again; review the diff, build the MSI/PKG and verify
   installed payload hashes, native process execution, firewall, upgrade and
   uninstall on dedicated runners.  Release ProductVersion/ProductCode and
   signature/notarization rules are independent controls and must be reviewed.

The `Zenz runtime lock integrity (read-only)` GitHub workflow runs the same
checks on each push/PR.  It does **not** mutate CI artifacts, MSI, PKG, Git, or
installed software.  An upstream version upgrade is never automatically
approved merely because the lock and staged hashes match.

## Scope boundaries

- Windows **installed-payload** verification still compares the physical
  installed `llama-server.exe` with the expected current hash; a lock match does
  not replace this end-to-end test.
- The historical MSI upgrade baseline is separate from the current runtime and
  must remain pinned to the historical build.
- The dual-liveness patch is active only on Apple platforms.  The Windows x64
  build historically includes the source patch but does not activate its
  conditional implementation; the ARM64 portable build does not apply it.
- macOS generated Universal executables/PKGs are not tracked in this lock as
  current files, and are separately audited against the stage/build contract.
- This initial migration uses **synchronized literal pins** in the existing
  consumers instead of changing executable build/install logic.  This is
  intentional to keep the first migration low-risk: the lock is the single
  *editing* source, and the CI check enforces that all controlled copies match.

## Linux x86-64 development staging

Build the server and scorer with the same
`--define=mozkey_linux_nagamochi=1` configuration. Apply the pinned tokenizer
and both liveness patches as described in the Linux runtime notes before
building llama-server. Stage in a new, private build directory on Linux with
Python 3.11 or newer and GNU readelf.

```bash
python3 -B tools/zenz_runtime/stage_linux_runtime.py \
  "$build_bin" "$verified_gguf" "$trusted_build_hashes" "$new_output"
(cd "$new_output" && sha256sum --check SHA256SUMS)
(cd "$staged_core" && sha256sum --check "$new_output/HOST.sha256")
```

Use absolute paths and a trusted, immutable build workspace. The input
manifest is an authenticated build record of the form `sha256  filename`
with two spaces, lowercase hex and one bare filename per line. Supply
mozc_server, mozc_zenz_launcher, mozc_zenz_scorer, mozc_zenz_guard and
llama-server from the same approved build. The format checks catch common
mix-ups. The build pipeline must establish the provenance of the manifest
and the artifacts. No network fetches or program execution of the inputs
take place during staging.

Only package the usr/ subtree of the new output. Keep both manifests for
verification. The server belongs to the core package. Require that exact
core when installing or updating the optional package. Runtime files belong
under /usr/lib/mozkey/ZenzRuntime and require system ownership. This is a
development payload. Distribution review, target ABI checks, signature
verification, package dependencies, and updating a running server still
belong to the release pipeline.
