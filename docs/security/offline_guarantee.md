# Secure Offline Guarantee

## Goal

This fork is designed to operate as an offline Japanese IME.

This policy covers the installed IME, its optional workers and the libraries
they load. Each release needs [evidence for the exact package](release_checklist.md).

## Runtime network policy

IME components must not initiate outbound Internet communication. Prohibited
activities include the following.

- cloud conversion
- usage statistics upload
- crash report upload
- auto-update
- online dictionary update
- online suggestion service
- remote configuration fetch
- telemetry
- opening external URLs from Mozc runtime processes

## Local-only design

Normal IME operation uses local resources.

- local system dictionary
- local user dictionary
- local user history
- local settings
- bundled Mitsume worker and local model when enabled
- bundled Zenz scorer, llama runtime and local nagamochi model when enabled

Input text is processed locally.

On Windows, Mitsume exchanges requests and scores over inherited standard
streams. The server can send permitted context and candidate text to the worker.
Test the privacy decisions before dispatch and when accepting a result.

For Windows Zenz builds, the scorer launches the bundled `llama-server.exe`
with a local GGUF model. The scorer asks Windows for a port by temporarily
binding to `127.0.0.1:0`. Verify that the scorer's own child listens only on
`127.0.0.1` and that authenticated inference succeeds.

The scorer generates a random API key for local requests. It passes the key
on the child command line, which limits protection against other processes
with access to that command line. The scorer's diagnostic output can include
the selected port and the key length. Keep the key, authorization headers,
command line, input and model output out of audit records.

## macOS offline verification

For macOS Zenz-bundled builds, Mozc communicates with its scorer through a
private, per-user Unix-domain socket. The scorer-to-`llama-server` connection
is authenticated and bound to randomized localhost (`127.0.0.1`) transport.

The macOS checks cover three areas.

- `python3 tools/check_macos_offline_source.py` for selected macOS/shared
  runtime source contracts.
- `python3 -m unittest discover -s tools/tests -p 'test_macos_offline_audit.py' -v`
  for the guard's regression cases.
- `src/mac/installer/zenz_runtime/verify_release_package.zsh` for the final
  unpacked PKG, including a native scorer inference probe and sampled `ps` /
  `lsof` socket audit of the scorer and descendants.

The sampled socket audit records no prompts or model outputs and rejects
observed non-loopback IP endpoints. It is **not an OS-enforced egress block**,
may miss short-lived connections, and does not cover every installed Mozkey
process. Native Intel verification and installed full-IME audits are separate
release requirements. Build-time dependency/model downloads are not treated
as installed-IME runtime communications.

See [macOS offline audit contract](macos_offline_audit.md) for the detailed
scope and limitations.

## Usage statistics and crash reports

The usage-statistics and crash-report option inherited from upstream is removed
from the administration and configuration dialogs.

The default `StatsConfigUtil` implementation is fixed to the null implementation
in this fork. Usage statistics cannot be enabled through the normal runtime
path.

## Windows source and binary checks

Use Python 3.11 or later from the repository root. The source check looks
for selected network API names in the configured source directories.
A source root with no eligible files fails the check.
The two generic binary checks search for `mozc*` and `mozkey_*` EXE and DLL
files and skip paths inside `.runfiles` directories. Use `--require-targets` so an empty search
fails. Without it an empty search reports a skip and exits successfully.

```powershell
python tools\check_no_network_symbols.py
python tools\check_no_network_imports.py --require-targets --root src\bazel-bin
python tools\check_no_network_strings.py --require-targets --root src\bazel-bin
```

The import check reads ordinary imports and RVA-based delay imports.
Only `mozc_zenz_scorer.exe` and `mozkey_zenz_scorer.exe` have allowances
for `winhttp.dll` and `ws2_32.dll` for the local transport. Check the actual
image, model, listener and connections independently. The release scorer
must ignore runtime and model path overrides.

The string check searches ASCII and both alignments of UTF-16LE. A match
for a prohibited marker such as `telemetry` fails the check. Matches for
`http://`, `https://`, `googleapis.com` and `usage_stats` require review.
A static hit alone cannot establish that a process sent data.

## Dedicated Windows product review

Generic discovery omits `llama-server.exe` and libraries such as Qt and
the Visual C++ runtime. Compare every shipped file with the expected
inventory. Verify the bundled llama binary for the target architecture and
the model against `src/zenz_runtime/llama_runtime.lock.json`.

For the supported x64 development layout, follow the
[Windows regression checks](windows_security_checks.md). The dedicated
checker reads saved MSI tables, blocked package hashes and staged files.
It checks all expected EXE and DLL roles, including the 32-bit TIP. For
the exact pinned x64 llama binary, it reports network imports separately
and still applies the marker check. Qt and CRT files retain the ordinary
rules. The checker stops at the first failure. Keep any unexamined roles
open and record the exact file digest, finding and review outcome.

An incomplete result blocks acceptance of that check. A match covers
the recorded layout and staged bytes only. Cabinet contents, provenance,
installed files and runtime behavior need independent verification.
Development packages remain blocked from installation and release.

## Windows Firewall hardening

The existing Mozc OSS installer requests outbound block rules for these
executables.

- mozc_server.exe
- mozc_tool.exe
- mozc_renderer.exe
- mozc_broker.exe
- mozc_cache_service.exe
- mozc_zenz_scorer.exe
- llama-server.exe

The installer attempts to remove the rules during uninstall. Both operations
are best effort. Local policy can reject changes without failing the MSI.
Check the effective rules and actual paths for the selected package.
Review additional executables, including any Mitsume worker, separately.
The dedicated development checker only proposes executable targets and
makes no firewall changes.

The native ARM64 installed-MSI job in `.github/workflows/windows.yaml` checks
all seven rules against the actual installed executable paths. With the rules
enabled, the scorer-to-llama
localhost E2E gate must still pass, scorer-owned `llama-server.exe` must listen
on loopback only, and the Zenz scorer / llama processes must have no
non-loopback TCP connection during the audit. The same gate verifies that
uninstall removes the rules.

The TIP DLL runs in its host. Program rules for Mozc executables do not
cover the host. Check the TIP and its loaded dependencies separately and
distinguish the host's own traffic during runtime observation.

## Runtime checks

In a clean Windows VM, use the exact installable release candidate and
synthetic input. Compare installed files with the reviewed inventory.
Exercise ordinary conversion, settings, dictionaries, learning and every
included AI path. Confirm actual scoring, recovery when a worker is
unavailable and continued operation with external networking disabled.

Observe process ownership, listeners and connections during each scenario.
Check for external traffic independently of the disconnected test. A
single socket snapshot can miss short-lived activity. Record the scope,
results and remaining gaps as described in the [checklist](release_checklist.md).

## Build-time network access

Builds may download dependencies and models. Document these downloads
separately from the installed IME tests.

## Local data protection

Dictionaries, history and settings can persist locally. Verify profile access
controls and use OS disk encryption such as BitLocker for protection at rest.
Disk encryption alone does not isolate processes in an active user session.

The Windows OSS client keeps recovery history in memory and skips writing
playback snapshots. Existing snapshots remain on disk. Test failure and retry paths
with synthetic markers and logging enabled. Check diagnostics for raw input,
context, candidates and results. Keep raw logs and dumps out of shared evidence.
