# Run only in disposable GitHub-hosted Windows test jobs.
$ErrorActionPreference = 'Stop'
if ($env:GITHUB_ACTIONS -ne 'true' -or $env:RUNNER_ENVIRONMENT -ne 'github-hosted' -or
    $env:GITHUB_JOB -notin @('test','test_arm64')) { throw 'Hosted test job required' }
$src = (Resolve-Path "$env:GITHUB_WORKSPACE\src").Path
Set-Location -LiteralPath $src
# GitHub-hosted Windows images also ship Bazelisk via npm.
$bazel = Get-Command bazelisk.exe -CommandType Application -ErrorAction SilentlyContinue |
    Select-Object -First 1 -ExpandProperty Source
if (-not $bazel) {
    $shim = Get-Command bazelisk.cmd -CommandType Application -ErrorAction Stop |
        Select-Object -First 1 -ExpandProperty Source
    $arch = switch ($env:RUNNER_ARCH) {
        'X64'   { 'amd64' }
        'ARM64' { 'arm64' }
        default { throw "Unsupported runner architecture: $env:RUNNER_ARCH" }
    }
    $bazel = Join-Path (Split-Path -Parent $shim) "node_modules\@bazel\bazelisk\bazelisk-windows_${arch}.exe"
    if (-not (Test-Path -LiteralPath $bazel -PathType Leaf)) {
        throw "Bazelisk binary missing: $bazel (shim: $shim)"
    }
}
Write-Host "Bazelisk [$env:RUNNER_ARCH] $bazel"
$guard = 'ExternalDictionaryManagerTest.WindowsReaderPrivilegeBoundary'
$target = '//dictionary:external_dictionary_manager_test'
# An elevated process must still reject access. No product overrides.
$evidence = Join-Path $env:RUNNER_TEMP "dictionary-guard.log"
& $bazel --batch test $target -c dbg --symlink_prefix=/ --nocache_test_results --test_output=all "--test_filter=$guard" --test_env=MOZC_EXPECT_ELEVATED=1 2>&1 | Tee-Object -FilePath $evidence
if ($LASTEXITCODE) { throw "Elevated guard failed ($LASTEXITCODE)" }

if (-not (Select-String -LiteralPath $evidence -SimpleMatch 'DICTIONARY_GUARD elevated=1 probe=0 candidate=0 local=0' -Quiet)) {
    throw 'Missing elevated probe'
}

# Use a short, dedicated workspace and a temporary, non-admin account.
# Do not share Bazel servers, output roots or user profiles between identities.
$id = 'mzt' + [guid]::NewGuid().ToString('N').Substring(0,9)
$dir = Join-Path ([IO.Path]::GetPathRoot($src)) $id
New-Item -ItemType Directory -Path $dir | Out-Null
$secret = New-Object System.Security.SecureString
foreach ($c in ('aB9!' + [Convert]::ToBase64String([Security.Cryptography.RandomNumberGenerator]::GetBytes(32))).ToCharArray()) {
    $secret.AppendChar($c)
}
$secret.MakeReadOnly()
$user = New-LocalUser -Name $id -Password $secret -AccountExpires (Get-Date).AddHours(3)
try {
    $group = Get-LocalGroup -SID 'S-1-5-32-545'
    if (-not (Get-LocalGroupMember -Group $group | Where-Object { $_.SID.Value -eq $user.SID.Value })) {
        Add-LocalGroupMember -Group $group -Member $user
    }
    & icacls.exe $dir /grant "*$($user.SID.Value):(OI)(CI)M"
    if ($LASTEXITCODE) { throw 'Cannot prepare test workspace' }
    # Keep the prepared dependencies. Exclude caches and Bazel output links.
    & robocopy.exe $env:GITHUB_WORKSPACE "$dir\repo" /E /XJ /R:1 /W:1 /NFL /NDL /NJH /NJS /NP /XD .git third_party_cache bazel-out bazel-bin bazel-testlogs bazel-src
    if ($LASTEXITCODE -ge 8) { throw "Copy failed ($LASTEXITCODE)" }
    Copy-Item -LiteralPath $bazel -Destination "$dir\bazelisk.exe"
    $cmd = @'
@echo off
setlocal
cd /d "%~dp0repo\src" || exit /b 1
set "HOME=%~dp0home"
set "USERPROFILE=%~dp0home"
set "APPDATA=%~dp0home\AppData\Roaming"
set "LOCALAPPDATA=%~dp0home\AppData\Local"
set "TEMP=%~dp0tmp"
set "TMP=%TEMP%"
set "BAZELISK_HOME=%~dp0bazelisk"
set "BAZEL_LLVM=%CD%\third_party\llvm"
set "ANDROID_NDK_HOME="
mkdir "%TEMP%" "%LOCALAPPDATA%" "%APPDATA%" || exit /b 1
whoami
"%~dp0bazelisk.exe" --batch --output_user_root=%~dp0b test //dictionary:external_dictionary_manager_test -c dbg --test_env=MOZC_EXPECT_ELEVATED=0 --test_filter=ExternalDictionaryManagerTest.WindowsReaderPrivilegeBoundary --nocache_test_results --test_output=all
if errorlevel 1 exit /b 1
"%~dp0bazelisk.exe" --batch --output_user_root=%~dp0b test ... -c dbg --build_tests_only --test_env=MOZC_EXPECT_ELEVATED=0 --test_output=errors
exit /b %errorlevel%
'@
    Set-Content -LiteralPath "$dir\test.cmd" -Value $cmd -Encoding ascii
    $credential = [pscredential]::new("$env:COMPUTERNAME\$id", $secret)
    $p = Start-Process -FilePath "$env:SystemRoot\System32\cmd.exe" -Credential $credential -LoadUserProfile -WorkingDirectory $dir -ArgumentList '/d /c test.cmd > tests.log 2>&1' -PassThru -Wait
    if (Test-Path "$dir\tests.log") {
        Get-Content -LiteralPath "$dir\tests.log" -Encoding utf8
    }
    if ($p.ExitCode -ne 0) { throw "Standard-user tests failed ($($p.ExitCode))" }
    if (-not (Select-String -LiteralPath "$dir\tests.log" -SimpleMatch 'DICTIONARY_GUARD elevated=0 probe=3 candidate=4 local=4' -Quiet)) {
        throw 'Missing standard-user probe'
    }
} finally {
    $secret.Dispose()
    Remove-LocalUser -SID $user.SID
}
# Do not propagate a successful robocopy status (1-7) to the Actions shell.
exit 0
