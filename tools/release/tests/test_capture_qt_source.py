"""Synthetic source-kit tests; no network or Qt compiler required."""
import hashlib
import io
import json
from pathlib import Path
import sys
import tarfile
import tempfile
import unittest
from unittest.mock import patch
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import capture_qt_source as qt


class QtSourceKitTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.repo = Path(self.temp.name)
        self.src = self.repo / 'src/third_party/qt_src'
        self.sdk = self.repo / 'src/third_party/qt'
        self.archive = self.repo / 'src/third_party_cache/qtbase-everywhere-src-6.9.1.tar.xz'
        self.archive.parent.mkdir(parents=True)
        self.header = self.src / qt.HEADER
        self.header.parent.mkdir(parents=True)
        self.header.write_bytes(qt.NEW.encode())
        (self.src / 'LICENSES').mkdir()
        (self.src / 'LICENSES/license.txt').write_bytes(b'license')
        with tarfile.open(self.archive, 'w:xz') as tf:
            for path, data in ((qt.HEADER, qt.OLD.encode()),
                               ('LICENSES/license.txt', b'license'),
                               ('examples/omitted', b'example')):
                ti = tarfile.TarInfo('qtbase-everywhere-src-6.9.1/' + path)
                ti.size = len(data)
                tf.addfile(ti, io.BytesIO(data))
        self.tools = self.repo / 'src/build_tools'
        self.tools.mkdir(parents=True)
        for p in qt.RECIPES:
            (self.tools / p).write_text('# fixture\n', encoding='utf-8')
        (self.tools / 'update_deps.py').write_text(
            f"QT6 = ArchiveInfo(url='https://download.qt.io/{self.archive.name}', "
            f"size={self.archive.stat().st_size}, sha256='{qt.digest(self.archive)}')\n", encoding='utf-8')
        for p in ['bin/Qt6Core.dll', 'bin/Qt6Gui.dll', 'bin/Qt6Widgets.dll',
                  'plugins/platforms/qwindows.dll']:
            f = self.sdk / p
            f.parent.mkdir(parents=True, exist_ok=True)
            f.write_bytes(p.encode())
        (self.repo / 'LICENSE').write_text('fixture license', encoding='utf-8')
        self.out = self.repo / 'out'
        self.sha = 'a' * 40

    def test_capture_and_bind(self):
        with patch.object(qt, 'source_identity'):
            kit = qt.capture(self.repo, '1.0.0', 'windows_x64', self.sha, self.out)
            with zipfile.ZipFile(kit) as z:
                self.assertIsNone(z.testzip())
                self.assertEqual(z.read(self.archive.name), self.archive.read_bytes())
                self.assertEqual(z.read('overlay/' + qt.HEADER), self.header.read_bytes())
                self.assertIn(b'+#elif', z.read('qyieldcpu.patch'))
                info = json.loads(z.read('manifest.json'))
                self.assertEqual(info['retained_regular_inputs_verified'], 2)
                self.assertEqual(len(info['sdk_sha256_before_packaging']), 4)
            candidate = self.repo / info['candidate_filename']
            candidate.write_bytes(b'candidate')
            binding = json.loads(qt.bind(self.repo, '1.0.0', 'windows_x64', self.sha,
                                         self.out, candidate).read_text())
            self.assertEqual(binding['candidate_sha256'], hashlib.sha256(b'candidate').hexdigest())
            self.assertEqual(binding['qt_source_kit_sha256'], qt.digest(kit))
            with self.assertRaises(FileExistsError):
                qt.capture(self.repo, '1.0.0', 'windows_x64', self.sha, self.out)
            with self.assertRaises(ValueError):
                qt.bind(self.repo, '1.0.0', 'windows_x64', 'b' * 40, self.out, candidate)

    def test_bind_rejects_changed_sdk(self):
        with patch.object(qt, 'source_identity'):
            qt.capture(self.repo, '1.0.0', 'windows_x64', self.sha, self.out)
            candidate = self.repo / qt.target_names('1.0.0', 'windows_x64')[0]
            candidate.write_bytes(b'candidate')
            (self.sdk / 'bin/Qt6Core.dll').write_bytes(b'other binary')
            with self.assertRaisesRegex(ValueError, 'SDK changed'):
                qt.bind(self.repo, '1.0.0', 'windows_x64', self.sha, self.out, candidate)

    def test_workflow_order(self):
        repo = Path(__file__).resolve().parents[3]
        win = (repo / '.github/workflows/windows-release-candidate.yml').read_text(encoding='utf-8')
        mac = (repo / '.github/workflows/macos_zenz_installable_candidate.yml').read_text(encoding='utf-8')
        self.assertLess(win.index('Capture Qt source kit'), win.index('Free temporary Qt source space'))
        self.assertLess(win.index('capture_qt_source.py bind'), win.index('Upload Qt source kit'))
        self.assertLess(mac.index('Capture Universal Qt source kit'), mac.index('Build separate installable candidate'))
        self.assertLess(mac.index('capture_qt_source.py bind'), mac.index('Upload Qt source kit'))
        self.assertIn('contents: read', win)
        self.assertIn('contents: read', mac)

    def test_wrong_header(self):
        self.header.write_bytes(qt.OLD.encode())
        with self.assertRaisesRegex(ValueError, 'compatibility header'):
            qt.verify_source(self.archive, self.src)

    def test_wrong_source(self):
        (self.src / 'LICENSES/license.txt').write_bytes(b'changed')
        with self.assertRaisesRegex(ValueError, 'Unexpected change'):
            qt.verify_source(self.archive, self.src)

    def test_missing_source(self):
        (self.src / 'LICENSES/license.txt').unlink()
        with self.assertRaisesRegex(ValueError, 'Missing'):
            qt.verify_source(self.archive, self.src)

    def test_bad_archive(self):
        self.archive.write_bytes(b'invalid')
        with patch.object(qt, 'source_identity'), self.assertRaisesRegex(ValueError, 'SHA-256'):
            qt.capture(self.repo, '1.0.0', 'windows_x64', self.sha, self.out)

    def test_target_names(self):
        self.assertEqual(qt.target_names('1.0.0', 'macos_universal'),
                         ('Mozkey_v1.0.0_macos_universal.pkg',
                          'Mozkey_v1.0.0_macos_universal_Qt_source.zip'))
        with self.assertRaises(ValueError):
            qt.target_names('../oops', 'windows_arm64')


if __name__ == '__main__':
    unittest.main()
