# Secure Offline Release Checklist

Use this checklist for the exact Windows release candidate. Start PowerShell
in the repository root with Python 3.11 or later. Stop on a failed command
and record any skipped checks. Use a disposable VM and synthetic data for
all MSI and runtime operations. Never install, rename or publish a blocked
development package.

## Source revision

- [ ] Record release branch, commit, upstream base, build date and toolchain.
- [ ] Record the package family, architecture, model selection and MSI SHA-256.
- [ ] Match the candidate to the source, build inputs and signing records.

## Build command

The existing Mozc OSS workflow uses this package target. Record any additional
options and verify which MSI the build produced.

```powershell
Push-Location src -ErrorAction Stop
try {
  bazelisk build --config oss_windows --config release_build package
  if ($LASTEXITCODE -ne 0) { throw 'Package build failed' }
} finally {
  Pop-Location
}
```

## Source checks

- [ ] Run the source check and all three synthetic suites in the
      [Windows regression checks](windows_security_checks.md). Verify that
      each suite discovered and ran its tests.
- [ ] Check the run for the intended revision. In
      [Secure Offline Checks](../../.github/workflows/secure-offline.yaml),
      the source job includes these suites. The binary job requires manual
      dispatch and checks the existing OSS package. A push or pull request
      alone provides no binary result from this workflow.

## Tests

- [ ] StatsConfigUtil test passed
- [ ] ConfigHandler test passed

```powershell
Push-Location src -ErrorAction Stop
try {
  bazelisk test --config oss_windows --config release_build --test_output=errors //config:stats_config_util_test //config:config_handler_test
  if ($LASTEXITCODE -ne 0) { throw 'Configuration tests failed' }
} finally {
  Pop-Location
}
```

- [ ] Exercise the Windows OSS playback and retry cases with logging active
      in a separate verification build. Confirm that the client neither creates
      nor extends a playback snapshot. Check that raw input, context, candidates
      and results stay out of the covered diagnostic paths.
- [ ] Run the input scope, stale callback and private learning tests.
      Keep test profile overrides and verification binaries out of the package.

## Build artifact checks

- [ ] Scan Bazel output for prohibited imports and hard-deny markers.
- [ ] Record report-only markers and the outcome of their review.

```powershell
python tools\check_no_network_imports.py --require-targets --root src\bazel-bin
if ($LASTEXITCODE -ne 0) { throw 'Import check failed' }
python tools\check_no_network_strings.py --require-targets --root src\bazel-bin
if ($LASTEXITCODE -ne 0) { throw 'String check failed' }
```

Generic discovery covers `mozc*` and `mozkey_*` executables and DLLs outside
runfiles. An empty search with `--require-targets` fails. Even a successful
search can omit files. Reconcile the complete expected inventory separately.

## Dedicated development packages

Use the [dedicated checker](windows_security_checks.md) only for a completed
build matching its reviewed x64 layout. Run `--review-layouts` to inspect
expectations and `--product-run` to check the staged tree, blocked MSI hashes
and saved table records. Keep the checker and its expected data independent
of the submitted package.

- [ ] Distinguish a layout preview from inspection of a specific build.
- [ ] Keep `INCOMPLETE` open. The checker stops at the first failure. Review
      remaining files independently. Preserve the exact role, digest, version,
      origin and finding for each affected file.
- [ ] Keep a `ws2_32.dll` import in `Qt6Core.dll` and a `telemetry` marker
      in `vcruntime140.dll` as separate findings when present. A supplier
      name or version string alone cannot clear either check. Record a separate
      assessment of the exact bytes and observed behavior.
- [ ] Treat `MATCH` as static evidence only. This check leaves cabinet contents,
      installed behavior and firewall enforcement unverified. Development
      builds remain ineligible for release.

## MSI-extracted binary checks

For an installable OSS candidate, create a fresh administrative image in the
VM. This command invokes Windows Installer. Set `$Msi` to the verified
absolute path of the release candidate.

```powershell
if (-not $Msi -or $Msi -notlike '*.msi') { throw 'Select an installable MSI' }
$extractDir = Join-Path $env:TEMP ('mozc-review-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $extractDir -ErrorAction Stop | Out-Null
$msiArgs = '/a "{0}" /qn TARGETDIR="{1}"' -f $Msi, $extractDir
$result = Start-Process msiexec.exe -ArgumentList $msiArgs -Wait -PassThru -ErrorAction Stop
if ($result.ExitCode -ne 0) { throw 'Administrative image failed' }
python tools\check_no_network_imports.py --require-targets --root $extractDir
if ($LASTEXITCODE -ne 0) { throw 'Extracted import check failed' }
python tools\check_no_network_strings.py --require-targets --root $extractDir
if ($LASTEXITCODE -ne 0) { throw 'Extracted string check failed' }
```

- [ ] Compare file names, paths, sizes, hashes and PE architectures against the
      reviewed inventory. Include each TIP, worker, plugin and runtime DLL.
- [ ] Review ordinary and delay imports, hard-deny markers and report-only
      hits for files outside generic discovery. Resolve parser errors and
      unexpected files before approving the candidate.
- [ ] For bundled `llama-server.exe`, verify the architecture-specific digest
      in `src/zenz_runtime/llama_runtime.lock.json` and review its network
      imports separately. The dedicated checker applies the marker policy to
      this pinned role. The scorer's allowances do not transfer to other files.

## Installed binary checks

Install the same verified candidate in the VM. Set `$InstallRoots` to the
actual product directories, including any separate 32-bit TIP location.

```powershell
if (-not $InstallRoots) { throw 'Missing installed roots' }
foreach ($root in $InstallRoots) {
  python tools\check_no_network_imports.py --require-targets --root $root
  if ($LASTEXITCODE -ne 0) { throw 'Installed import check failed' }
  python tools\check_no_network_strings.py --require-targets --root $root
  if ($LASTEXITCODE -ne 0) { throw 'Installed string check failed' }
}
```

- [ ] Reconcile installed hashes, loaded images and model files with the
      reviewed payload. Check ownership and write permissions on their paths.
- [ ] Investigate missing, extra or substituted files and review all remaining
      import and string findings. Retain evidence without user-specific paths.

## Zenz localhost transport checks

For builds with Zenz, set `$Scorer` to the verified installed scorer path.

- [ ] Confirm the release scorer ignores runtime, model and port overrides.
      This string check supplements the runtime test.

```powershell
function Test-ZenzReleaseMarker {
  param(
    [string]$Path,
    [string]$Needle
  )

  $bytes = [System.IO.File]::ReadAllBytes($Path)
  $utf8 = [System.Text.Encoding]::UTF8.GetString($bytes)
  $utf16 = [System.Text.Encoding]::Unicode.GetString($bytes)
  $odd = [System.Text.Encoding]::Unicode.GetString($bytes, 1, $bytes.Length - 1)

  [pscustomobject]@{
    Needle = $Needle
    FoundUtf8 = $utf8.Contains($Needle)
    FoundUtf16 = ($utf16.Contains($Needle) -or $odd.Contains($Needle))
    FoundAny = ($utf8.Contains($Needle) -or $utf16.Contains($Needle) -or $odd.Contains($Needle))
  }
}

Test-ZenzReleaseMarker $Scorer "MOZC_ZENZ_LLAMA_SERVER"
Test-ZenzReleaseMarker $Scorer "MOZC_ZENZ_MODEL"
Test-ZenzReleaseMarker $Scorer "MOZC_ZENZ_PORT"
Test-ZenzReleaseMarker $Scorer "MOZC_ZENZ_CTX"
Test-ZenzReleaseMarker $Scorer "MOZC_ZENZ_THREADS"
Test-ZenzReleaseMarker $Scorer "MOZC_ZENZ_N_PREDICT"
```

Check these expected marker results.

```text
MOZC_ZENZ_LLAMA_SERVER  FoundAny = False
MOZC_ZENZ_MODEL         FoundAny = False
MOZC_ZENZ_PORT          FoundAny = False
MOZC_ZENZ_CTX           FoundAny = True
MOZC_ZENZ_THREADS       FoundAny = True
MOZC_ZENZ_N_PREDICT     FoundAny = True
```

- [ ] Confirm OS port assignment and a successful readiness probe for the
      scorer's own child. DebugView can show these messages during launch.

```text
[mozc-zenz-scorer] http_port_mode=os_assigned_loopback
[mozc-zenz-scorer] api_key_bytes=64
[mozc-zenz-scorer] launch llama-server port=<assigned port> api_key_bytes=64
[mozc-zenz-scorer] ready probe succeeded
```

- [ ] Verify that diagnostics omit the API key, authorization header and raw
      prompt or completion. Retain only the check result. Exclude command
      lines and raw traces from shared evidence.
- [ ] Verify that the scorer-owned `llama-server.exe` listens only on
      `127.0.0.1`. Check ownership and image identity before setting
      `$LlamaPid`. Require a listener during active inference.

```powershell
if (-not $LlamaPid) { throw 'Missing verified runtime PID' }
$listeners = @(Get-NetTCPConnection -OwningProcess $LlamaPid -State Listen -ErrorAction Stop)
if (-not $listeners.Count -or @($listeners | Where-Object LocalAddress -ne '127.0.0.1').Count) {
  throw 'Loopback listener check failed'
}
```

- [ ] Zenz correction request succeeds through the scorer

Look for the following response metadata when tracing is enabled.

```text
[zenz-pipe] Convert response status=0
[zenz] async response ok=true timeout=false
```

- [ ] a partial or stalled named-pipe request is bounded and the scorer accepts a subsequent client after its configured I/O deadline
- [ ] an unread scorer response does not leave `FlushFileBuffers` blocked indefinitely
- [ ] after a stalled peer is released, the scorer can process the next request successfully
- [ ] an idle named-pipe accept deadline is treated as normal polling and does not emit repeated error logs
- [ ] Windows client stalled-response and `ZenzLiveCorrector::Stop()` cancellation tests pass without cached test results
- [ ] For shared cancellation changes, check the macOS Unix-domain socket shutdown tests separately.

## Windows Firewall checks

These names apply to the existing Mozc OSS family. Compare all seven rules
with the actual installed paths. Check coverage for additional executables
such as a Mitsume worker separately. A proposed rule list cannot establish
effective firewall policy.

- [ ] Outbound block rules exist for Mozc runtime executables

```powershell
Get-NetFirewallRule -PolicyStore ActiveStore -DisplayName "Mozc Offline - Block *" -ErrorAction Stop
```

- [ ] Firewall rules target Mozc executable paths

```powershell
Get-NetFirewallRule -PolicyStore ActiveStore -DisplayName "Mozc Offline - Block *" -ErrorAction Stop |
  Get-NetFirewallApplicationFilter |
  Select-Object Program
```

Check these executable names under their verified installation roots.

```text
mozc_server.exe
mozc_tool.exe
mozc_renderer.exe
mozc_broker.exe
mozc_cache_service.exe
mozc_zenz_scorer.exe
llama-server.exe
```

- [ ] Firewall rules are outbound block rules

```powershell
Get-NetFirewallRule -PolicyStore ActiveStore -DisplayName "Mozc Offline - Block *" -ErrorAction Stop |
  Select-Object DisplayName, Direction, Action, Enabled, Profile
```

Verify all four rule properties.

```text
Direction: Outbound
Action: Block
Enabled: True
Profile: Any
```

- [ ] IME still works with the firewall rules enabled
- [ ] Uninstall removes Mozc firewall rules

```powershell
Get-NetFirewallRule -PolicyStore ActiveStore -ErrorAction Stop |
  Where-Object DisplayName -Like "Mozc Offline - Block *"
```

Confirm that the query succeeds and no product rules remain in the active policy.

## Architecture / package lifecycle checks

Use the following checks for architecture-specific Windows Zenz releases.

- [ ] x64 MSI contains x64 `mozc_zenz_scorer.exe` and x64 `llama-server.exe`
- [ ] ARM64 MSI contains ARM64 `mozc_zenz_scorer.exe` and ARM64 `llama-server.exe`
- [ ] bundled model SHA-256 matches `src/zenz_runtime/llama_runtime.lock.json`
- [ ] ARM64 MSI is tested on a native `windows-11-arm` runner from the exact
      package artifact that would be released
- [ ] installed ARM64 `llama-server.exe --version` succeeds
- [ ] installed ARM64 canonical Zenz semantic gate passes
- [ ] installed scorer named-pipe context E2E passes
- [ ] scorer-owned llama listener is loopback-only
- [ ] scorer / llama have no non-loopback TCP connection during the audit

Apply these upgrade checks to the existing Mozc OSS family only.

- [ ] ProductVersion is greater than the previous published release
- [ ] ProductCode differs from the previous package
- [ ] Mozc UpgradeCode remains `{DD94B570-B5E2-4100-9D42-61930C611D8A}`
- [ ] normal MSI upgrade from the previous release succeeds without forced
      `REINSTALL=ALL REINSTALLMODE=amus`
- [ ] legacy Zenz runtime files that are no longer part of the current package
      are removed by the upgrade
- [ ] post-upgrade Zenz scorer E2E passes
- [ ] uninstall removes current Zenz payload, product registration, and firewall
      rules

Development CI artifacts may exercise same-version upgrades. A published
upgrade still requires a higher ProductVersion.

## Runtime checks

Run these checks on the verified installation before uninstalling it.

- [ ] Confirm installed product identity
- [ ] Enable the candidate input method
- [ ] Type Japanese text
- [ ] Open config dialog
- [ ] Open dictionary tool
- [ ] Open administration dialog
- [ ] Confirm IME works with network disabled
- [ ] Confirm no external connections from Mozc core runtime processes
- [ ] For Zenz-bundled builds, confirm local Zenz correction works
- [ ] For Zenz-bundled builds, confirm no external listener is exposed by `llama-server.exe`
- [ ] Confirm actual scoring by every bundled Mitsume model and verify that
      optional worker failure preserves ordinary conversion.
- [ ] Exercise a new TIP session and a reused server. Verify that changing
      focus or entering a protected field prevents stale candidate reuse.
      Check ordinary learning and private-mode behavior separately.
- [ ] Observe the TIP host, workers and loaded dependencies during connected
      tests. Attribute traffic to the correct process and document any gaps
      in observation. A disconnected test alone cannot establish this.
- [ ] Keep sandbox record comparisons separate from live measurements.
      A matching fixture provides no evidence of effective privileges.

Use one or more of the following observation tools.

- Windows Defender Firewall log
- Resource Monitor
- Process Monitor
- pktmon
- Wireshark

## Release artifacts

- [ ] MSI filename and SHA-256 match the tested release candidate
- [ ] Resolve release blockers and record the disposition of every finding before publishing
- [ ] Source commit SHA included in release notes
- [ ] Build command included in release notes
- [ ] Known limitations documented

## Documentation

- [ ] README links to `docs/security/offline_guarantee.md`
- [ ] README links to `docs/security/release_checklist.md`
- [ ] README describes the OSS installer's best-effort outbound firewall rules
- [ ] README describes Zenz localhost transport at a high level without exposing low-level implementation details
- [ ] Security docs identify both scorer names and the local WinHTTP and Winsock allowances
- [ ] Release notes distinguish offline operation from build-time dependency downloads
- [ ] Release notes explain the scope of local data protection and disk encryption
