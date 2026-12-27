"""Contract regression tests; stdlib only, no checkout mutation."""
from __future__ import annotations

import pathlib
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
import verify_source_contract as c


class ReleaseContractTests(unittest.TestCase):
    def test_version_valid(self):
        self.assertEqual((1, 0, 0), c.parse_version("1.0.0"))
        self.assertEqual((0, 7, 7), c.parse_version("0.7.7"))

    def test_version_rejects_noncanonical_and_injection(self):
        for text in ("v1.0.0", "1.00.0", "01.0.0", "1.0", "1.0.0;echo", "1.0.0\n", "-1.0.0"):
            with self.subTest(text=text), self.assertRaises(ValueError):
                c.parse_version(text)

    def test_version_source_requires_exact_assignments(self):
        with tempfile.TemporaryDirectory() as d:
            f = pathlib.Path(d) / "version.bzl"
            f.write_text("\n".join(f"{k} = {i}" for k, i in zip(c.VERSION_KEYS, (1, 0, 0))), encoding="utf-8")
            self.assertEqual((1, 0, 0), c.load_release_parts(f))
            f.write_text(f.read_text() + "\n" + "MOZKEY_RELEASE_VERSION_MAJOR = 2\n", encoding="utf-8")
            with self.assertRaises(ValueError):
                c.load_release_parts(f)

    def test_version_limits(self):
        with tempfile.TemporaryDirectory() as d:
            f = pathlib.Path(d) / "version.bzl"
            f.write_text("\n".join(f"{k} = {i}" for k, i in zip(c.VERSION_KEYS, (156, 0, 0))), encoding="utf-8")
            with self.assertRaises(ValueError):
                c.load_release_parts(f)

    def test_origin_restriction(self):
        for ok in ("https://github.com/koyasi777/mozkey.git", "git@github.com:koyasi777/mozkey.git"):
            self.assertTrue(c.EXPECTED_ORIGIN.fullmatch(ok))
        for no in ("https://github.com/other/mozkey", "https://evil.test/koyasi777/mozkey", "https://github.com/koyasi777/mozkey.evil"):
            self.assertFalse(c.EXPECTED_ORIGIN.fullmatch(no))

    def write_dictionary_fixture(self, repo):
        import json
        lock = {
            'schema_version': 1,
            'purpose': 'test',
            'merge_ut': {'revision': '1' * 40, 'children': [
                {'name': 'mozcdic-ut-place-names', 'repository': 'example/place', 'revision': '2' * 40},
                {'name': 'mozcdic-ut-sudachidict', 'repository': 'example/sudachi', 'revision': '3' * 40},
            ]},
            'personal_names': {'repository': 'example/person', 'revision': '4' * 40},
            'wikipedia': {'snapshot': '20260101', 'filename': 'index.bz2',
                          'url': 'https://example.org/index.bz2', 'sha256': 'A' * 64},
        }
        notice = (
            '## merge-ut-dictionaries — dictionary construction\n'
            f'- Locked revision: `{"1" * 40}`\n'
            '### Place names / Japan Post postal-code data\n'
            '- Source: https://github.com/example/place\n'
            f'- Locked revision: `{"2" * 40}`\n'
            '### SudachiDict-derived entries\n'
            '- Converted dictionary: https://github.com/example/sudachi\n'
            f'- Locked revision: `{"3" * 40}`\n'
            '## Personal names\n'
            '- Source: https://github.com/example/person\n'
            f'- Locked revision: `{"4" * 40}`\n'
            '### Japanese Wikipedia index used for cost calculation\n'
            '- Snapshot: `20260101`\n'
            '- Locked file:\n  `index.bz2`\n'
            '- Source URL:\n  https://example.org/index.bz2\n'
            f'- Locked SHA-256:\n  `{"A" * 64}`\n'
        )
        lock_path = repo / 'tools/dictionary/locks/daily_sources.json'
        notice_path = repo / 'src/data/installer/DICTIONARY_NOTICES.md'
        for path, contents in ((lock_path, json.dumps(lock)), (notice_path, notice)):
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(contents, encoding='utf-8')
        return lock_path, notice_path, lock, notice

    def test_dictionary_notices_real_checkout(self):
        c.check_dictionary_notices(pathlib.Path(__file__).resolve().parents[3])

    def test_dictionary_notices_reject_stale_fields(self):
        with tempfile.TemporaryDirectory() as d:
            repo = pathlib.Path(d)
            _, path, _, notice = self.write_dictionary_fixture(repo)
            c.check_dictionary_notices(repo)
            for before, after in (
                *((str(i) * 40, '0' * 40) for i in range(1, 5)),
                ('20260101', '20260102'),
                ('`index.bz2`', '`old.bz2`'),
                ('https://example.org/index.bz2', 'https://example.org/old.bz2'),
                ('A' * 64, 'B' * 64),
                ('https://github.com/example/person', 'https://github.com/example/old'),
            ):
                with self.subTest(before=before):
                    path.write_text(notice.replace(before, after), encoding='utf-8')
                    with self.assertRaisesRegex(ValueError, 'Dictionary notice mismatch'):
                        c.check_dictionary_notices(repo)

    def test_dictionary_notices_require_scoped_unique_fields(self):
        with tempfile.TemporaryDirectory() as d:
            repo = pathlib.Path(d)
            _, path, _, notice = self.write_dictionary_fixture(repo)
            field = f'- Locked revision: `{"4" * 40}`\n'
            for invalid in (
                notice.replace(field, ''),
                notice.replace(field, field * 2),
                notice.replace(field, '') + '\n## Unrelated\n' + field,
                notice + '\n## Personal names\n',
            ):
                with self.subTest(invalid=invalid):
                    path.write_text(invalid, encoding='utf-8')
                    with self.assertRaises(ValueError):
                        c.check_dictionary_notices(repo)

    def test_release_inventory_rejects_standalone_dictionary(self):
        import capture_dictionary_provenance as inventory
        with tempfile.TemporaryDirectory() as d:
            repo = pathlib.Path(d)
            for name in inventory.ROOTS:
                (repo / name).mkdir(parents=True)
            for name in ('nico_pixiv/source.txt', 'profiled/dic-nico-pixiv-delta.txt'):
                file = repo / 'src/data/dictionary_koyasi/generated' / name
                file.parent.mkdir(parents=True)
                file.write_text('test', encoding='utf-8')
                with self.assertRaisesRegex(ValueError, 'Standalone dictionary'):
                    inventory.collect(repo)
                file.unlink()

    def test_dictionary_notices_reject_new_sources(self):
        import json
        with tempfile.TemporaryDirectory() as d:
            repo = pathlib.Path(d)
            path, _, lock, _ = self.write_dictionary_fixture(repo)
            lock['merge_ut']['children'].append(
                {'name': 'new-source', 'repository': 'example/new', 'revision': '6' * 40})
            path.write_text(json.dumps(lock), encoding='utf-8')
            with self.assertRaisesRegex(ValueError, 'child sources changed'):
                c.check_dictionary_notices(repo)

    def test_contract_with_synthetic_source(self):
        import json
        with tempfile.TemporaryDirectory() as d:
            repo = pathlib.Path(d)
            fake = {
                'src/version.bzl': '\n'.join(f'{key} = {num}' for key, num in zip(c.VERSION_KEYS, (1, 0, 0))),
                'src/config.bzl': 'BRANDING = "Mozc"\n',
                'src/win32/installer/BUILD.bazel': (
                    '_MSI_FILE = "Mozc64.msi" if BRANDING == "Mozc"\n'
                    '"//win32/installer/zenz_runtime:llama-server.exe"\n'
                    '"//win32/installer/zenz_runtime:models/nagamochi-v1-stage2-Q5_K_M.gguf"\n'),
                'src/win32/installer/installer_oss_64bit.wxs': '<Package Name="Mozkey" Manufacturer="koyasi777" />\n',
                'src/win32/installer/build_installer.py': f'{c.EXPECTED_UPGRADE_CODE}\nversion.GetMozkeyMsiVersion()\n',
                'src/zenz_runtime/llama_runtime.lock.json': json.dumps({
                    'model': {'sha256': 'a'*64,
                              'windows_file': 'src/win32/installer/zenz_runtime/models/nagamochi-v1-stage2-Q5_K_M.gguf'},
                    'windows': {
                        'x64': {'pe_machine': '0x8664', 'sha256': 'b'*64,
                                'path': 'src/win32/installer/zenz_runtime/x64/llama-server.exe'},
                        'arm64': {'pe_machine': '0xAA64', 'sha256': 'c'*64,
                                  'path': 'src/win32/installer/zenz_runtime/arm64/llama-server.exe'},
                    }}),
            }
            for rel, contents in fake.items():
                path = repo / rel
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(contents, encoding='utf-8')
            self.write_dictionary_fixture(repo)
            info = c.check_contract(repo, '1.0.0')
            self.assertTrue(info['dictionary_notices_match_lock'])
            self.assertEqual('101.0.0', info['expected_msi_product_version'])
            self.assertEqual('Mozkey_v1.0.0_windows_x64.msi',
                             info['expected_release_filenames']['windows_x64'])
            self.assertEqual('Mozkey_v1.0.0_windows_arm64.msi',
                             info['expected_release_filenames']['windows_arm64'])
            self.assertEqual('Mozkey_v1.0.0_macos_universal.pkg',
                             info['expected_release_filenames']['macos_universal'])
            self.assertEqual('C' * 64, info['llama_arm64_sha256'])
            notice_path = repo / 'src/data/installer/DICTIONARY_NOTICES.md'
            notice = notice_path.read_text(encoding='utf-8')
            notice_path.write_text(notice.replace('4' * 40, '0' * 40), encoding='utf-8')
            with self.assertRaisesRegex(ValueError, 'Dictionary notice mismatch'):
                c.check_contract(repo, '1.0.0')
            notice_path.write_text(notice, encoding='utf-8')
            with self.assertRaises(ValueError):
                c.check_contract(repo, '0.7.7')
            (repo / 'src/config.bzl').write_text('BRANDING = "GoogleJapaneseInput"', encoding='utf-8')
            with self.assertRaises(ValueError):
                c.check_contract(repo, '1.0.0')

    def test_release_workflows_use_canonical_namer(self):
        repo = pathlib.Path(__file__).resolve().parents[3]
        windows = (repo / 'tools/release/Verify-WindowsMsiCandidate.ps1').read_text(encoding='utf-8')
        macos = (repo / '.github/workflows/macos_zenz_installable_candidate.yml').read_text(encoding='utf-8')
        windows_ci = (repo / '.github/workflows/windows-release-candidate.yml').read_text(encoding='utf-8')
        self.assertIn('artifact_name.py', windows)
        self.assertIn('tools/release/artifact_name.py', macos)
        self.assertIn('steps.resolve_artifact.outputs.filename', macos)
        self.assertIn('steps.verify_msi.outputs.filename', windows_ci)
        self.assertNotIn('Mozkey_v${ReleaseVersion}_${Architecture}.msi', windows)
        self.assertNotIn('Mozkey_v${EXPECTED_RELEASE_VERSION}_macos_universal.pkg', macos)

    def test_workflow_does_not_publish_or_sign(self):
        workflow = (pathlib.Path(__file__).resolve().parents[3] /
                    ".github/workflows/windows-release-candidate.yml").read_text(encoding="utf-8")
        self.assertIn("'tools/dictionary/locks/daily_sources.json'", workflow)
        self.assertIn("'src/data/installer/DICTIONARY_NOTICES.md'", workflow)
        self.assertIn("contents: read", workflow)
        self.assertIn("github.ref == 'refs/heads/main'", workflow)
        self.assertIn("if-no-files-found: error", workflow)
        self.assertNotIn("signpath/", workflow.lower())
        self.assertNotIn("SIGNPATH_API_TOKEN", workflow)
        self.assertNotIn("action-gh-release", workflow)
        self.assertNotIn("contents: write", workflow)
        self.assertNotIn("actions/cache@", workflow)
        self.assertIn('windows-11-arm', workflow)
        self.assertIn('windows-2025', workflow)
        self.assertIn('matrix.arch', workflow)
        self.assertIn('fail-fast: false', workflow)
        self.assertNotIn('win_universal_installer', workflow)
        self.assertIn('if-no-files-found: error', workflow)


if __name__ == "__main__":
    unittest.main()
