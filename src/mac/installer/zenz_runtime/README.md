# macOS nagamochi runtime assets

The nagamochi-enabled macOS package embeds the following runtime under
`Mozc.app/Contents/Resources/ZenzRuntime`:

```text
ZenzRuntime/
├── mozc_zenz_scorer
├── mozc_zenz_guard
├── llama-server
├── BUILD-CONTRACT.txt
├── models/
│   └── nagamochi-v1-stage2-Q5_K_M.gguf
└── licenses/
```

`mozc_zenz_scorer` is built by Bazel as one Universal Mach-O executable.
`llama-server` is also one same-path Universal executable containing both
`arm64` and `x86_64` slices. The GGUF model is architecture-neutral.

The large runtime assets and generated build contract are staged locally and
are intentionally excluded from Git:

```text
llama-server
BUILD-CONTRACT.txt
models/nagamochi-v1-stage2-Q5_K_M.gguf
```

## Source contract

The runtime is built from the exact llama.cpp source contract below:

```text
Repository:
https://github.com/ggml-org/llama.cpp.git

Tag:
v0.7.0

Commit:
620d2225cc436ab0b001e3200e590e3b286ef9ab
```

Mozkey applies the tracked compatibility patch:

```text
patches/llama-vocab-gpt2-small-japanese-char.patch
SHA-256:
6db5c11b2da8415d6b37200ec6aa4f3fdcdde8efb1e7a71375fe331a7b0e829a
```

The patched `src/llama-vocab.cpp` identity is:

```text
3a65249edbcaf4a21742e44f89a2be810a75e53c892bb5905e1a5dc71227184d
```

The patch classifies the model tokenizer pre-tokenizer
`gpt2-small-japanese-char` as the llama.cpp GPT-2 vocabulary pre-type.

The historical directory name, Bazel flag and scorer executable are kept
for packaging compatibility. The model file, notice, startup options and
scorer protocol are specific to nagamochi v1 Stage 2. Use a fresh output
directory even when a Zenz build of llama.cpp already exists.

The pinned model source is:

```text
Repository:
Miwa-Keita/nagamochi-v1-stage2-gguf

Revision:
f8c94fb3efe4915b21dddf8bdeafd3a27682d8d4

Remote filename:
model-Q5_K_M.gguf

Packaged filename:
nagamochi-v1-stage2-Q5_K_M.gguf

SHA-256:
bac5d6a0e9dd3a110c51b242eb9239f278e1bf8a5747a8611de8b0af9743c05c
```

## Formal Universal runtime builder

`build_universal_runtime.zsh` is the source-of-truth runtime builder. It:

1. clones the exact llama.cpp tag and verifies the exact commit;
2. configures both arm64 and x86_64 build directories while the source is
   still clean so generated build-info records the pinned commit;
3. applies the tracked Japanese tokenizer and dual-liveness patches;
4. builds arm64 natively and x86_64 through the validated cross-build path;
5. validates architecture, macOS 12.0 deployment target, system-only dynamic
   libraries, and the tokenizer marker on each thin binary;
6. combines the generated thin binaries with `lipo`;
7. verifies that the Universal slices preserve the generated thin binaries;
8. acquires or accepts the exact pinned GGUF model and verifies its hash;
9. performs a native Apple Silicon model-load and history completion smoke test on a
   temporary ad-hoc-signed copy; and
10. writes `BUILD-CONTRACT.txt` containing the exact generated binary hashes,
    builder identity, source identity, patch identity, model identity, and
    build-environment provenance.

The recovered build policy remains:

```text
CMAKE_BUILD_TYPE=Release
CMAKE_OSX_DEPLOYMENT_TARGET=12.0
BUILD_SHARED_LIBS=OFF
GGML_ACCELERATE=ON
GGML_BLAS=OFF
GGML_CCACHE=OFF
GGML_CPU_KLEIDIAI=OFF
GGML_METAL=ON
GGML_METAL_EMBED_LIBRARY=ON
GGML_NATIVE=OFF
GGML_OPENMP=OFF
LLAMA_BUILD_COMMON=ON
LLAMA_BUILD_EXAMPLES=OFF
LLAMA_BUILD_MTMD=OFF
LLAMA_BUILD_SERVER=ON
LLAMA_BUILD_TESTS=OFF
LLAMA_BUILD_TOOLS=ON
LLAMA_BUILD_UI=OFF
LLAMA_LLGUIDANCE=OFF
LLAMA_OPENSSL=OFF
LLAMA_SUBPROCESS=ON
LLAMA_USE_PREBUILT_UI=OFF
LLAMA_USE_SYSTEM_GGML=OFF
```

For the x86_64 build on an Apple Silicon host, the builder explicitly enters
CMake cross-compiling mode with `CMAKE_SYSTEM_NAME=Darwin`,
`CMAKE_SYSTEM_PROCESSOR=x86_64`, and
`CMAKE_OSX_ARCHITECTURES=x86_64`. In llama.cpp v0.7.0, the former
`llama-ui-embed-host` helper is no longer built. CMake generates
`tools/ui/ui.cpp` and `tools/ui/ui.h` for each architecture, with
`LLAMA_BUILD_UI=OFF` and `LLAMA_USE_PREBUILT_UI=OFF` to avoid UI builds and
prebuilt UI downloads. The formal builder checks both CMake caches and
both generated source pairs before combining the arm64 and x86_64 binaries.

Create a fresh runtime output directory:

```bash
src/mac/installer/zenz_runtime/build_universal_runtime.zsh \
  "$HOME/Downloads/mozkey-macos-nagamochi-runtime"
```

If the exact pinned model already exists locally, avoid downloading it again:

```bash
MOZKEY_ZENZ_MODEL_SOURCE="$HOME/path/to/nagamochi-v1-stage2-Q5_K_M.gguf" \
  src/mac/installer/zenz_runtime/build_universal_runtime.zsh \
  "$HOME/Downloads/mozkey-macos-nagamochi-runtime"
```

The output is:

```text
mozkey-macos-nagamochi-runtime/
├── llama-server
├── BUILD-CONTRACT.txt
├── logs/
└── models/
    └── nagamochi-v1-stage2-Q5_K_M.gguf
```

The release output `llama-server` is intentionally left unsigned. Signing is
performed later by the Mozkey package pipeline after `lipo`, first on the raw
inference helpers and then on their parent app.

## BUILD-CONTRACT semantics

The generated binary SHA-256 values are build outputs, not globally fixed
release constants. The source identity, patch identity, build recipe, model
identity, architecture contract, and deployment target are fixed. The staging
step requires the runtime artifact to have been produced by the current
tracked builder and verifies the generated hashes recorded in its own
`BUILD-CONTRACT.txt`.

This avoids treating a one-machine prototype hash as the permanent release
definition while retaining byte-level validation within each concrete build.

## Stage the formal runtime

From the repository root:

```bash
src/mac/installer/zenz_runtime/stage_runtime_assets.zsh \
  "$HOME/Downloads/mozkey-macos-nagamochi-runtime"
```

The staging script verifies:

```text
BUILD-CONTRACT format
current tracked builder SHA-256
exact llama.cpp repository/tag/commit
exact tracked patch SHA-256
exact patched llama-vocab.cpp SHA-256
exact model repository/revision/SHA-256
generated Universal SHA-256
generated arm64 and x86_64 slice SHA-256 values
arm64 + x86_64 architecture presence
macOS 12.0 deployment target on both slices
system-only dynamic-library dependencies
Japanese tokenizer compatibility marker on both slices
dual-liveness patch identity and worker marker on both slices
Git-ignore state of llama-server, model, and BUILD-CONTRACT.txt
```

It then stages all three generated release inputs:

```text
llama-server
models/nagamochi-v1-stage2-Q5_K_M.gguf
BUILD-CONTRACT.txt
```

If those files are already staged, verify them in place from the repository
root. This reuses the same build-contract and slice checks without installing
files, clearing extended attributes, or starting the runtime.

```bash
zsh -f src/mac/installer/zenz_runtime/stage_runtime_assets.zsh --check-staged
```

## Build a nagamochi-enabled Universal macOS package

After staging:

```bash
cd src

bazelisk \
  --output_user_root="$HOME/.cache/bazel_mozkey_macos_zenz_package" \
  build \
  --config=oss_macos \
  --config=release_build \
  --macos_cpus=x86_64,arm64 \
  --define=MOZKEY_INSTALLABLE=0 \
  --define=macos_zenz_runtime=1 \
  //mac:package \
  --verbose_failures
```

`--define=macos_zenz_runtime=1` is required for a distributable nagamochi-enabled
package. Without it, the generic clean-checkout package build intentionally
does not refer to the Git-excluded runtime/model/build-contract assets.

**This example is intentionally a guarded, non-installable PKG build.** For an audited package explicitly intended for installation, replace `--define=MOZKEY_INSTALLABLE=0` with `--define=MOZKEY_INSTALLABLE=1` alongside `--config=oss_macos`. The runtime flag alone does not permit installation. Verify the extracted preinstall and receipt version before use. See [macOS installer regression tests](../../MOZKEY_MACOS_INSTALL_TESTING.md) for safety conditions, orphan-receipt recovery, and known input-source visibility limitations.

A successful Bazel build alone is not a release gate. The final `.pkg` must
still be expanded and validated for the actual packaged Universal executables,
deployment targets, model and license identities, embedded build contract,
nested code signatures, Distribution constraints, and native runtime
behavior on Apple Silicon and Intel.

## Inspect a guarded package while using an installed IME

Run from `src` after the guarded build. The audit directory must be new.

```bash
runtime="$PWD/mac/installer/zenz_runtime"
MOZKEY_ZENZ_EXPECTED_CONTRACT="$runtime/BUILD-CONTRACT.txt" \
  zsh -f "$runtime/verify_release_package.zsh" \
  bazel-bin/mac/Mozc.pkg "$HOME/Downloads/mozkey-nagamochi-payload" --payload-only
```

This checks that the extracted preinstall matches the non-installable stage-1
script, that the runtime contains only the pinned nagamochi model in `models/`,
and that the static checks through nested code signatures pass. It writes
`payload-audit.txt` and exits before the native probe build, scorer launch and
socket checks. The outer package signature is reported for information only.
Full native verification on both architectures remains a separate step.

## Verify the final package

`verify_release_package.zsh` is the package-level release verifier. It operates
on the expanded final `.pkg`, not on Bazel inputs.

It verifies:

```text
Distribution minimum macOS and architecture policy
embedded BUILD-CONTRACT provenance
model and license identities
Universal Mozc / mozc_zenz_scorer / mozc_zenz_guard / llama-server executables
macOS 12.0 deployment target on both slices
system-only scorer, guard and llama-server dependencies
tokenizer compatibility marker on both llama-server slices
nested code signatures
native mozc_zenz_scorer -> llama-server -> model request over the production
Unix-domain wire protocol
sampled IPv4 / IPv6 socket audit for the packaged scorer and descendants
```

The verifier refuses the native runtime test if another scorer is already
accepting connections on the production socket. This prevents a false pass
against an installed or unrelated scorer process.

The inference test now invokes `tools/macos_offline_socket_audit.py` and saves
`offline-sockets.json` beside the package audit. The sampled `ps` / `lsof`
checks reject non-loopback IP endpoints and observation errors. This is a
**detection gate, not an outbound firewall**: connections between samples may
be missed, and the test does not audit every component of an installed IME.

Run the independent macOS source gate and its regression tests from the
repository root:

```bash
python3 tools/check_macos_offline_source.py
python3 -m unittest discover -s tools/tests -p 'test_macos_offline_audit.py' -v
```

CI runs these checks using `.github/workflows/macos_secure_offline.yml`.
See the [macOS offline audit contract](../../../../docs/security/macos_offline_audit.md)
for coverage, evidence, and remaining release requirements.

Example:

```bash
MOZKEY_ZENZ_EXPECTED_CONTRACT="$PWD/mac/installer/zenz_runtime/BUILD-CONTRACT.txt" \
  mac/installer/zenz_runtime/verify_release_package.zsh \
  bazel-bin/mac/Mozc.pkg \
  "$HOME/Downloads/mozkey-nagamochi-package-audit"
```

The same verifier is intended to run against the exact same package artifact
on both an Apple Silicon runner and a native Intel runner.

## CI and release boundary

`.github/workflows/macos_zenz_formal_package_dual_native.yml` is the retained
formal architecture/runtime package gate. It builds the runtime through the
tracked builder, stages it through the tracked staging contract, builds one
Universal nagamochi-enabled `.pkg`, verifies that package on Apple Silicon, records
the package / BUILD-CONTRACT / source-commit identities, and then verifies the
exact same package artifact on a native Intel runner.

The formal package gate runs for pull requests targeting `main`, pushes to
`main`, and manual dispatch. A pull request is exempt from the build and native
tests when every changed path belongs to the workflow's Windows-only allowlist.
The check names are preserved for branch protection. Other pull requests,
pushes to `main`, and manual runs validate the complete package because changes
outside the runtime directory can affect the final app and package.

The generic `.github/workflows/macos.yaml` package jobs remain intentionally
separate. They verify normal macOS buildability without requiring the
Git-excluded nagamochi runtime assets and must not be treated as the distributable
nagamochi release gate.

The formal CI package gate validates nested executable signatures, but it does
not by itself establish the final Developer ID package-signing or notarization
state. Production signing/notarization remains a downstream release step. The
runtime builder therefore continues to emit an unsigned Universal
`llama-server`; the package pipeline signs nested helpers only after `lipo`,
before signing their parent app.

## Updating the llama.cpp pin

Do not replace the current llama.cpp pin with a moving branch or unverified
`HEAD`. A llama.cpp update is a separate audited change.

For a re-pin:

1. select and record an exact upstream tag/commit;
2. determine whether the tracked `gpt2-small-japanese-char` compatibility patch
   is still required, already upstream, or must be adapted;
3. update the builder/staging/verifier source identities together;
4. rebuild arm64 and x86_64 from the same source/build policy;
5. recreate the Universal runtime and BUILD-CONTRACT;
6. run native Apple Silicon and native Intel verification; and
7. require the same final package artifact to pass the dual-native package gate
   before accepting the new pin.

The previously validated b10268 / `6b5224cfccdb9caf4c0a0a87692fddad22c7e969` runtime remains
the macOS known-good release baseline until the v0.7.0 Universal build
and dual-native package gates pass. The source pin above describes the
v0.7.0 development target, not a validated distributable runtime.
