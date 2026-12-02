"""Regression tests for Windows SDK selection in the Qt build entry point."""

import argparse
import contextlib
import io
import os
import pathlib
import sys
import tempfile
import unittest
from unittest import mock

import build_qt


class BuildQtSdkTest(unittest.TestCase):

  def parse(self, *options, windows=True):
    with (
        mock.patch.object(build_qt, 'is_windows', return_value=windows),
        mock.patch.object(build_qt, 'is_mac', return_value=not windows),
        mock.patch.object(build_qt.platform, 'uname') as uname,
        mock.patch.object(sys, 'argv', ['build_qt.py', '--release', *options]),
    ):
      uname.return_value.machine = 'AMD64'
      return build_qt.parse_args()

  def test_default(self):
    with mock.patch.dict(os.environ, {'BAZEL_WINSDK_FULL_VERSION': '10.0.26100.0'}):
      self.assertIsNone(self.parse().windows_sdk_version)

  def test_explicit(self):
    args = self.parse('--windows_sdk_version=10.0.26100.0', '--target_arch=arm64')
    self.assertEqual(args.windows_sdk_version, '10.0.26100.0')
    self.assertEqual(args.target_arch, 'arm64')

  def test_empty_and_non_windows_rejected(self):
    for options, windows in (
        (['--windows_sdk_version='], True),
        (['--windows_sdk_version=10.0.26100.0'], False),
    ):
      with self.subTest(options=options, windows=windows):
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as cm:
          self.parse(*options, windows=windows)
        self.assertEqual(cm.exception.code, 2)

  def test_sdk_forwarded_to_both_architectures(self):
    for host, target, expected in (
        ('AMD64', 'x64', ('amd64', 'x64')),
        ('AMD64', 'arm64', ('amd64', 'x64_arm64')),
        ('ARM64', 'arm64', ('arm64', 'arm64')),
        ('ARM64', 'x64', ('arm64', 'arm64_x64')),
    ):
      for version in (None, '10.0.26100.0'):
        with self.subTest(host=host, target=target, version=version):
          args = argparse.Namespace(
              target_arch=target, vcvarsall_path='custom.bat',
              windows_sdk_version=version,
          )
          host_env, target_env = {'PATH': 'host'}, {'PATH': 'target'}
          with (
              mock.patch.object(build_qt.platform, 'uname') as uname,
              mock.patch.object(build_qt, 'get_vs_env_vars', side_effect=[host_env, target_env]) as get_env,
              contextlib.redirect_stdout(io.StringIO()),
          ):
            uname.return_value.machine = host
            self.assertEqual(build_qt.get_windows_build_environments(args), (host_env, target_env))
          self.assertEqual(get_env.call_args_list, [
              mock.call(expected[0], 'custom.bat', windows_sdk_version=version),
              mock.call(expected[1], 'custom.bat', windows_sdk_version=version),
          ])

  def test_main_preflights_before_builds_and_passes_environments(self):
    args = self.parse('--windows_sdk_version=10.0.26100.0', '--target_arch=arm64')
    calls = mock.Mock()
    host_env, target_env = {'PATH': 'host'}, {'PATH': 'target'}
    calls.get_vs_env_vars.side_effect = [host_env, target_env]
    with (
        mock.patch.object(build_qt, 'is_linux', return_value=False),
        mock.patch.object(build_qt, 'is_mac', return_value=False),
        mock.patch.object(build_qt, 'is_windows', return_value=True),
        mock.patch.object(build_qt, 'parse_args', return_value=args),
        mock.patch.object(build_qt.platform, 'uname') as uname,
        mock.patch.object(build_qt, 'get_vs_env_vars', calls.get_vs_env_vars),
        mock.patch.object(build_qt, 'build_host_on_windows', calls.host),
        mock.patch.object(build_qt, 'build_on_windows', calls.target),
        contextlib.redirect_stdout(io.StringIO()),
    ):
      uname.return_value.machine = 'AMD64'
      build_qt.main()
    self.assertEqual(calls.mock_calls, [
        mock.call.get_vs_env_vars('amd64', None, windows_sdk_version='10.0.26100.0'),
        mock.call.get_vs_env_vars('x64_arm64', None, windows_sdk_version='10.0.26100.0'),
        mock.call.host(args, host_env),
        mock.call.target(args, target_env),
    ])

  def test_failed_preflight_never_extracts_or_builds(self):
    for effects in ([ValueError('invalid SDK')], [{'PATH': 'host'}, ChildProcessError('missing SDK')]):
      with self.subTest(effects=effects):
        args = self.parse('--windows_sdk_version=10.0.26100.0', '--target_arch=arm64')
        with (
            mock.patch.object(build_qt, 'is_linux', return_value=False),
            mock.patch.object(build_qt, 'is_mac', return_value=False),
            mock.patch.object(build_qt, 'is_windows', return_value=True),
            mock.patch.object(build_qt, 'parse_args', return_value=args),
            mock.patch.object(build_qt.platform, 'uname') as uname,
            mock.patch.object(build_qt, 'get_vs_env_vars', side_effect=effects),
            mock.patch.object(build_qt, 'extract_qt_src') as extract,
            mock.patch.object(build_qt, 'exec_command') as execute,
            contextlib.redirect_stdout(io.StringIO()),
        ):
          uname.return_value.machine = 'AMD64'
          with self.assertRaises(type(effects[-1])):
            build_qt.main()
          extract.assert_not_called()
          execute.assert_not_called()

  def test_build_commands_use_prepared_environment(self):
    with tempfile.TemporaryDirectory() as directory:
      root = pathlib.Path(directory)
      args = argparse.Namespace(
          qt_src_dir=str(root / 'src'), qt_host_dir=str(root / 'host'),
          qt_dest_dir=str(root / 'dest'), debug=False, release=True, dryrun=True,
      )
      for builder, label in ((build_qt.build_host_on_windows, 'host'), (build_qt.build_on_windows, 'target')):
        with self.subTest(builder=builder.__name__):
          env = {'PATH': label, 'WINDOWSSDKVERSION': '10.0.26100.0\\'}
          with (
              mock.patch.object(build_qt, 'extract_qt_src'),
              mock.patch.object(build_qt, 'get_ninja_dir', return_value=None),
              mock.patch.object(build_qt.shutil, 'which', return_value='tool.exe'),
              mock.patch.object(build_qt, 'make_host_configure_options', return_value=[]),
              mock.patch.object(build_qt, 'make_configure_options', return_value=[]),
              mock.patch.object(build_qt, 'get_vs_env_vars') as get_env,
              mock.patch.object(build_qt, 'exec_command') as execute,
              contextlib.redirect_stdout(io.StringIO()),
          ):
            builder(args, env)
          get_env.assert_not_called()
          self.assertEqual(execute.call_count, 3)
          for call in execute.call_args_list:
            self.assertIs(call.kwargs['env'], env)
            self.assertEqual(env['WINDOWSSDKVERSION'], '10.0.26100.0\\')
            self.assertTrue(call.kwargs['dryrun'])
          if label == 'target':
            self.assertEqual(env['QT_HOST_PATH'], str((root / 'host').resolve()))


if __name__ == '__main__':
  unittest.main()
