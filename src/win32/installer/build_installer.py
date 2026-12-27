# -*- coding: utf-8 -*-
# Copyright 2010-2021, Google Inc.
# All rights reserved.
#
# Redistribution and use in source and binary forms, with or without
# modification, are permitted provided that the following conditions are
# met:
#
#     * Redistributions of source code must retain the above copyright
# notice, this list of conditions and the following disclaimer.
#     * Redistributions in binary form must reproduce the above
# copyright notice, this list of conditions and the following disclaimer
# in the documentation and/or other materials provided with the
# distribution.
#     * Neither the name of Google Inc. nor the names of its
# contributors may be used to endorse or promote products derived from
# this software without specific prior written permission.
#
# THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
# "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
# LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
# A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
# OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
# SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
# LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
# DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
# THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
# (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
# OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

"""Runs wix.exe to build the installer."""

import argparse
import hashlib
import json
import os
import pathlib
import subprocess

from build_tools import mozc_version
from build_tools import vs_util


def exec_command(args: list[str], cwd: str) -> None:
  """Runs the given command then returns the output.

  Args:
    args: The command to be executed.
    cwd: The current working directory.

  Raises:
    ChildProcessError: When the given command cannot be executed.
  """
  process = subprocess.Popen(
      args,
      stdout=subprocess.PIPE,
      stderr=subprocess.PIPE,
      shell=False,
      text=True,
      encoding='utf-8',
      cwd=cwd)
  stdout, stderr = process.communicate()
  exitcode = process.wait()

  if exitcode != 0:
    command = ' '.join(args)
    msgs = ['Failed to execute command:', '', command, '', f'cwd={cwd}']
    if stdout:
      msgs += ['-----stdout-----', stdout]
    if stderr:
      msgs += ['-----stderr-----', stderr]
    raise ChildProcessError('\n'.join(msgs))


def verify_nagamochi_model(path: pathlib.Path, lock_path: pathlib.Path) -> None:
  """Reject stale or substituted GGUF inputs before invoking WiX."""
  pin = json.loads(lock_path.read_text(encoding='utf-8-sig'))['model']
  if (pin['repository'] != 'Miwa-Keita/nagamochi-v1-stage2-gguf' or
      pin['file'] != path.name or path.stat().st_size != pin['size_bytes']):
    raise ValueError('Invalid nagamochi model identity')
  digest = hashlib.sha256()
  with path.open('rb') as stream:
    for block in iter(lambda: stream.read(1024 * 1024), b''):
      digest.update(block)
  if digest.hexdigest() != pin['sha256'].lower():
    raise ValueError('Invalid nagamochi model SHA-256')


def find_redist_crt_dir(redist_root: pathlib.Path, arch: str) -> pathlib.Path:
    arch_dir = redist_root.joinpath(arch).resolve()
    required = (
        'msvcp140.dll',
        'msvcp140_1.dll',
        'msvcp140_2.dll',
        'vcruntime140.dll',
        'vcruntime140_1.dll',
    )

    def is_valid_dir(path: pathlib.Path) -> bool:
        return path.is_dir() and all(path.joinpath(name).exists() for name in required)

    # まず標準的な Microsoft.VC*.CRT を直接見る
    direct_candidates = sorted(
        [p for p in arch_dir.glob('Microsoft.VC*.CRT') if is_valid_dir(p)],
        key=lambda p: p.name,
    )
    if direct_candidates:
        return direct_candidates[-1]

    # 次に再帰的に探索して、実際に DLL が入っているディレクトリを拾う
    for dll_name in ('msvcp140.dll', 'vcruntime140.dll'):
        for match in arch_dir.rglob(dll_name):
            candidate = match.parent
            if is_valid_dir(candidate):
                return candidate.resolve()

    raise FileNotFoundError(
        f'Could not find CRT redistributable directory containing {required} under: {arch_dir}'
    )


def mitsume_worker(filename: str, arch: str) -> pathlib.Path:
  """Check the staged direct worker before WiX assigns its installed name."""
  path = pathlib.Path(filename).resolve()
  if path.name != 'mozkey_mitsume_worker_direct_16.exe':
    raise ValueError(f'Expected a direct-16 Mitsume worker: {path}')
  with path.open('rb') as worker:
    header = worker.read(64)
    offset = int.from_bytes(header[60:], 'little')
    if len(header) != 64 or header[:2] != b'MZ' or offset < 64:
      raise ValueError(f'Invalid Mitsume worker header: {path}')
    worker.seek(offset)
    machine = {'x64': 0x8664, 'arm64': 0xAA64}[arch]
    if worker.read(6) != b'PE\0\0' + machine.to_bytes(2, 'little'):
      raise ValueError(f'Expected a {arch} Mitsume worker: {path}')
  return path


def run_wix4(args) -> None:
  """Run 'dotnet tool run wix build ...'.

  Args:
    args: args
  """
  arch = args.arch

  vcvarsall_hint = None
  if args.vs_install_dir:
    vcvarsall_hint = str(
        pathlib.Path(args.vs_install_dir).joinpath(
            'Auxiliary', 'Build', 'vcvarsall.bat'
        )
    )

  # 'VCTOOLSREDISTDIR' environment variable is the same among x86, x64 and arm64
  # architectures, so just using 'x64' should be fine here.
  vs_env = vs_util.get_vs_env_vars('x64', vcvarsall_hint)
  redist_root = pathlib.Path(vs_env['VCTOOLSREDISTDIR']).resolve()
  # The CRT redist subfolder is named after the platform toolset, not the
  # MSVC compiler version: VS 2022 ships 'Microsoft.VC143.CRT' (toolset v143,
  # MSVC 14.3x/14.4x) while VS 2026 ships 'Microsoft.VC145.CRT' (toolset
  # v145, MSVC 14.50+). v144 was skipped. Pick the subfolder by reading the
  # MSVC compiler minor version that vcvarsall.bat exports as
  # 'VCTOOLSVERSION'.
  vc_tools_minor = int(vs_env['VCTOOLSVERSION'].split('.')[1])
  crt_subdir = (
      'Microsoft.VC145.CRT' if vc_tools_minor >= 50 else 'Microsoft.VC143.CRT'
  )
  redist_64bit = redist_root.joinpath(arch).joinpath(crt_subdir)
  version_file = pathlib.Path(args.version_file).resolve()
  version = mozc_version.MozcVersion(version_file)
  credit_file = pathlib.Path(args.credit_file).resolve()
  document_dir = credit_file.parent
  qt_dir = pathlib.Path(args.qt_core_dll).parent.parent.resolve()
  icon_path = pathlib.Path(args.icon_path).resolve()
  mozc_tip32 = pathlib.Path(args.mozc_tip32).resolve()
  mozc_tip64 = pathlib.Path(args.mozc_tip64).resolve()
  mozc_broker = pathlib.Path(args.mozc_broker).resolve()
  mozc_server = pathlib.Path(args.mozc_server).resolve()
  mozc_cache_service = pathlib.Path(args.mozc_cache_service).resolve()
  mozc_renderer = pathlib.Path(args.mozc_renderer).resolve()
  mozc_tool = pathlib.Path(args.mozc_tool).resolve()
  custom_action = pathlib.Path(args.custom_action).resolve()

  zenz_scorer = pathlib.Path(args.zenz_scorer).resolve()
  zenz_llama_server = pathlib.Path(args.zenz_llama_server).resolve()
  zenz_model = pathlib.Path(args.zenz_model).resolve()
  verify_nagamochi_model(zenz_model, pathlib.Path(args.zenz_runtime_lock))

  wix_path = pathlib.Path(args.wix_path).resolve()

  branding = args.branding
  upgrade_code = ''
  omaha_guid = ''
  omaha_client_key = ''
  omaha_clientstate_key = ''
  if branding == 'GoogleJapaneseInput':
    upgrade_code = 'C1A818AF-6EC9-49EF-ADCF-35A40475D156'
    omaha_guid = 'DDCCD2A9-025E-4142-BCEB-F467B88CF830'
    omaha_client_key = f'Software\\Google\\Update\\Clients\\{{{omaha_guid}}}'
    omaha_clientstate_key = (
        f'Software\\Google\\Update\\ClientState\\{{{omaha_guid}}}'
    )
  elif branding == 'Mozc':
    upgrade_code = 'DD94B570-B5E2-4100-9D42-61930C611D8A'

  # Keep the original Mozc build identity separate from the installer version.
  msi_version = (version.GetMozkeyMsiVersion() if branding == 'Mozc'
                 else version.GetVersionString())
  omaha_channel_type = 'dev' if version.IsDevChannel() else 'stable'
  vs_configuration_name = 'Debug' if args.debug_build else 'Release'

  commands = [
      f'{wix_path}',
      'build',
      '-nologo',
      '-arch', arch,
      '-define', f'MozcVersion={version.GetVersionString()}',
      '-define', f'MsiVersion={msi_version}',
      '-define', f'UpgradeCode={upgrade_code}',
      '-define', f'OmahaGuid={omaha_guid}',
      '-define', f'OmahaClientKey={omaha_client_key}',
      '-define', f'OmahaClientStateKey={omaha_clientstate_key}',
      '-define', f'OmahaChannelType={omaha_channel_type}',
      '-define', f'VSConfigurationName={vs_configuration_name}',
      '-define', f'ReleaseRedistCrt64Dir={redist_64bit}',
      '-define', f'AddRemoveProgramIconPath={icon_path}',
      '-define', f'MozcTIP32Path={mozc_tip32}',
      '-define', f'MozcTIP64Path={mozc_tip64}',
      '-define', f'MozcBroker64Path={mozc_broker}',
      '-define', f'MozcServer64Path={mozc_server}',
      '-define', f'MozcCacheService64Path={mozc_cache_service}',
      '-define', f'MozcRenderer64Path={mozc_renderer}',
      '-define', f'MozcToolPath={mozc_tool}',
      '-define', f'CustomActions64Path={custom_action}',
      '-define', f'ZenzScorerPath={zenz_scorer}',
      '-define', f'ZenzLlamaServerPath={zenz_llama_server}',
      '-define', f'ZenzModelPath={zenz_model}',
      '-define', f'DocumentsDir={document_dir}',
      '-define', f'QtDir={qt_dir}',
      '-define', 'QtVer=6',
      '-out', args.output,
      '-src', args.wxs_path,
  ]
  if args.mitsume_medium:
    if not args.mitsume_worker:
      raise ValueError('Medium requires the shared Mitsume worker and Nano')
    commands += ['-define', 'MitsumeMedium=1']
  universal = args.enable_win_universal_installer
  if bool(args.mitsume_arm64_worker) != bool(universal and args.mitsume_worker):
    raise ValueError('Only a universal Mitsume installer requires a second worker')
  if args.mitsume_worker:
    if branding != 'Mozc' or arch not in ('x64', 'arm64'):
      raise ValueError('Mitsume requires a Mozc x64 or ARM64 installer')
    if universal and arch != 'x64':
      raise ValueError('The universal installer uses an x64 server')
    needs_arm = universal or arch == 'arm64'
    if (bool(args.mozc_tip64arm) != needs_arm or
        bool(args.mozc_tip64x) != needs_arm):
      raise ValueError('Expected the ARM64 TIP pair for ARM64 and universal MSIs')
    worker = mitsume_worker(args.mitsume_worker, arch)
    commands += ['-define', f'MitsumeDir={worker.parent}']
    if universal:
      arm_worker = mitsume_worker(args.mitsume_arm64_worker, 'arm64')
      arm_crt = redist_root / 'arm64' / crt_subdir
      commands += [
          '-define', f'MitsumeArm64WorkerPath={arm_worker}',
          '-define', f'MitsumeArm64CrtDir={arm_crt}',
      ]
  if args.mozc_tip64arm and args.mozc_tip64x:
    mozc_tip64arm = pathlib.Path(args.mozc_tip64arm).resolve()
    mozc_tip64x = pathlib.Path(args.mozc_tip64x).resolve()
    commands += [
        '-define', f'MozcTIP64ArmPath={mozc_tip64arm}',
        '-define', f'MozcTIP64XPath={mozc_tip64x}',
    ]
    if args.enable_win_universal_installer:
      commands += ['-define', 'MozcUniversalInstaller=Yes']
  exec_command(commands, cwd=os.getcwd())


def main():
  parser = argparse.ArgumentParser()
  parser.add_argument('--output', type=str)
  parser.add_argument('--version_file', type=str)
  parser.add_argument('--mozc_tool', type=str)
  parser.add_argument('--mozc_renderer', type=str)
  parser.add_argument('--mozc_server', type=str)
  parser.add_argument('--mozc_broker', type=str)
  parser.add_argument('--mozc_cache_service', type=str)
  parser.add_argument('--mozc_tip32', type=str)
  parser.add_argument('--mozc_tip64', type=str)
  parser.add_argument('--mozc_tip64arm', type=str)
  parser.add_argument('--mozc_tip64x', type=str)
  parser.add_argument('--custom_action', type=str)
  parser.add_argument('--mitsume_worker', type=str)
  parser.add_argument('--mitsume_arm64_worker', type=str)
  parser.add_argument('--mitsume_medium', action='store_true')
  parser.add_argument('--zenz_scorer', type=str)
  parser.add_argument('--zenz_llama_server', type=str)
  parser.add_argument('--zenz_model', type=str)
  parser.add_argument('--zenz_runtime_lock', type=str, required=True)
  parser.add_argument('--icon_path', type=str)
  parser.add_argument('--credit_file', type=str)
  parser.add_argument('--qt_core_dll', type=str)
  parser.add_argument('--wxs_path', type=str)
  parser.add_argument('--wix_path', type=str)
  parser.add_argument('--branding', type=str)
  parser.add_argument(
      '--debug_build', dest='debug_build', default=False, action='store_true'
  )
  parser.add_argument(
      '--arch',
      dest='arch',
      default='x64',
      choices=['x64', 'arm64'],
  )
  parser.add_argument(
      '--enable_win_universal_installer',
      dest='enable_win_universal_installer',
      default=False,
      action='store_true',
  )
  parser.add_argument(
      '--vs_install_dir',
      type=str,
      default='',
      help='Path to the Visual Studio VC directory (same as BAZEL_VC).',
  )

  args = parser.parse_args()

  run_wix4(args)


if __name__ == '__main__':
  main()
