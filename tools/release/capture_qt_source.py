#!/usr/bin/env python3
# Copyright 2026 Mozkey contributors.
# SPDX-License-Identifier: BSD-3-Clause
"""Capture a Qt source-delivery kit after the formal CI Qt build.

No download, build, installation, or publication. The kit preserves the full
upstream archive (including its legal notices), the actual patched header and
build recipes. A separate binding records the candidate and kit identities.
Neither operation constitutes legal approval or proof of binary reproducibility.
"""
from __future__ import annotations

import argparse
import ast
import difflib
import hashlib
import json
from pathlib import Path, PurePosixPath
import re
import subprocess
import tarfile
import tempfile
import zipfile

from artifact_name import ReleaseTarget, artifact_name

HEADER = 'src/corelib/thread/qyieldcpu.h'
OLD = '#if __has_builtin(__yield)\n'
NEW = ('#if __has_builtin(__builtin_arm_yield)\n'
       '    __builtin_arm_yield();\n'
       '#elif __has_builtin(__yield)\n')
RECIPES = ('build_qt.py', 'update_deps.py', 'vs_util.py', 'progress_printer.py')
TARGETS = {
    'windows_x64': ('windows', 'x64', 'msi', []),
    'windows_arm64': ('windows', 'arm64', 'msi', ['--target_arch=arm64']),
    'macos_universal': ('macos', 'universal', 'pkg', ['--macos_cpus=x86_64,arm64']),
}


def digest(path: Path) -> str:
    with path.open('rb') as f:
        return stream_digest(f)


def stream_digest(f) -> str:
    h = hashlib.sha256()
    for chunk in iter(lambda: f.read(1024 * 1024), b''):
        h.update(chunk)
    return h.hexdigest()


def pinned_archive(recipe: Path) -> tuple[str, int, str]:
    """Read the single literal QT6 lock without executing dependency code."""
    nodes = [n.value for n in ast.parse(recipe.read_text(encoding='utf-8')).body
             if isinstance(n, ast.Assign) and any(isinstance(t, ast.Name) and
                 t.id == 'QT6' for t in n.targets)]
    if len(nodes) != 1 or not isinstance(nodes[0], ast.Call):
        raise ValueError('Cannot identify QT6 archive lock')
    node = nodes[0]
    if not isinstance(node.func, ast.Name) or node.func.id != 'ArchiveInfo' or node.args:
        raise ValueError('Unexpected QT6 lock format')
    values = {kw.arg: ast.literal_eval(kw.value) for kw in node.keywords}
    url, size, sha = values['url'], values['size'], values['sha256']
    if not (isinstance(url, str) and url.startswith('https://download.qt.io/')
            and re.fullmatch(r'qtbase-everywhere-src-[0-9]+\.[0-9]+\.[0-9]+\.tar\.xz', url.rsplit('/', 1)[-1])
            and isinstance(size, int) and size > 0
            and isinstance(sha, str) and re.fullmatch(r'[0-9a-f]{64}', sha)):
        raise ValueError('Unexpected Qt archive identity')
    return url, size, sha


def verify_source(archive: Path, source: Path) -> tuple[bytes, bytes, int]:
    """Check archived regular inputs retained by the existing extraction filter.

    Generated build outputs and archive link targets are not compared here.
    Any unexpected change to a retained regular input fails closed.
    """
    root = archive.name.removesuffix('.tar.xz')
    seen = set()
    original = patched = None
    count = 0
    with tarfile.open(archive, 'r|xz') as tf:
        for member in tf:
            parts = PurePosixPath(member.name).parts
            if not parts or parts[0] != root or '..' in parts or '\\' in member.name:
                raise ValueError(f'Unexpected archive path: {member.name}')
            if len(parts) < 2 or parts[1] in ('examples', 'tests') or not member.isfile():
                continue
            rel = '/'.join(parts[1:])
            if rel in seen:
                raise ValueError(f'Duplicate archive input: {rel}')
            seen.add(rel)
            actual = source.joinpath(*parts[1:])
            if not actual.is_file() or actual.is_symlink():
                raise ValueError(f'Missing or non-regular source input: {rel}')
            with tf.extractfile(member) as f:
                if rel == HEADER:
                    original = f.read()
                    text = original.decode('utf-8').replace('\r\n', '\n')
                    if text.count(OLD) != 1:
                        raise ValueError('Qt compatibility patch input changed; review recipe')
                    expected = text.replace(OLD, NEW).encode('utf-8')
                    patched = actual.read_bytes()
                    if patched.replace(b'\r\n', b'\n') != expected:
                        raise ValueError('Qt compatibility header does not match expected patch')
                elif stream_digest(f) != digest(actual):
                    raise ValueError(f'Unexpected change to Qt archive input: {rel}')
            count += 1
    if original is None or patched is None:
        raise ValueError('Qt compatibility header not found')
    return original, patched, count


def sdk_inventory(sdk: Path, target: str) -> dict[str, str]:
    if target.startswith('windows_'):
        paths = ['bin/Qt6Core.dll', 'bin/Qt6Gui.dll', 'bin/Qt6Widgets.dll',
                 'plugins/platforms/qwindows.dll']
    else:
        paths = [f'lib/{n}.framework/Versions/A/{n}' for n in
                 ('QtCore', 'QtGui', 'QtWidgets', 'QtPrintSupport')]
        paths += ['plugins/platforms/libqcocoa.dylib']
    return {p: digest(sdk / p) for p in paths}


def target_names(version: str, target: str) -> tuple[str, str]:
    system, arch, fmt, _ = TARGETS[target]
    candidate = artifact_name(version, ReleaseTarget(system, arch, fmt))
    return candidate, f'Mozkey_v{version}_{target}_Qt_source.zip'


def source_identity(repo: Path, expected: str) -> None:
    if not re.fullmatch(r'[0-9a-f]{40}', expected):
        raise ValueError('Invalid expected Git SHA')
    head = subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=repo, text=True).strip()
    if head != expected:
        raise ValueError('Source SHA mismatch')
    subprocess.run(['git', 'diff', '--quiet', 'HEAD', '--', 'LICENSE',
                    *('src/build_tools/' + p for p in RECIPES),
                    'tools/release/capture_qt_source.py',
                    '.github/workflows/windows-release-candidate.yml',
                    '.github/workflows/macos_zenz_installable_candidate.yml'],
                   cwd=repo, check=True)


def capture(repo: Path, version: str, target: str, sha: str, output: Path) -> Path:
    source_identity(repo, sha)
    candidate, kit_name = target_names(version, target)
    tools = repo / 'src/build_tools'
    url, size, expected = pinned_archive(tools / 'update_deps.py')
    archive = repo / 'src/third_party_cache' / url.rsplit('/', 1)[-1]
    if archive.stat().st_size != size or digest(archive) != expected:
        raise ValueError('Qt archive size or SHA-256 mismatch')
    original, patched, count = verify_source(archive, repo / 'src/third_party/qt_src')
    inventory = sdk_inventory(repo / 'src/third_party/qt', target)
    patch = ''.join(difflib.unified_diff(
        original.decode('utf-8').splitlines(keepends=True),
        patched.decode('utf-8').replace('\r\n', '\n').splitlines(keepends=True),
        fromfile='a/' + HEADER, tofile='b/' + HEADER))
    recipes = {f'src/build_tools/{name}': (tools / name).read_bytes() for name in RECIPES}
    manifest = {
        'schema': 1, 'source_commit': sha, 'release_version': version,
        'target': target, 'candidate_filename': candidate,
        'qt_archive': {'url': url, 'name': archive.name, 'size': size, 'sha256': expected},
        'patched_header_sha256': hashlib.sha256(patched).hexdigest(),
        'retained_regular_inputs_verified': count,
        'recipe_sha256': {p: hashlib.sha256(b).hexdigest() for p, b in recipes.items()},
        'qt_build_args': ['--release', '--confirm_license'] + TARGETS[target][3],
        'sdk_sha256_before_packaging': inventory,
        'scope': 'SOURCE_KIT_AND_SDK_EVIDENCE_NOT_RELEASE_APPROVAL',
    }
    output.mkdir(parents=True, exist_ok=True)
    dest = output / kit_name
    if dest.exists():
        raise FileExistsError(dest)
    # Preserve the official compressed archive verbatim, including all notices.
    # Store the actual modified header separately and the corresponding diff.
    readme = f'''Qt source kit for {candidate}\nSource commit: {sha}\n\nThe upstream archive contains the complete Qt Base source and its license\nnotices. To obtain the modified source, extract it and replace {HEADER}\nwith overlay/{HEADER}, or apply qyieldcpu.patch (not both).\nThe compatibility change addresses QTBUG-145239 / Qt review 724619.\nThe included Mozkey build recipe applies this same change automatically to\nthe original archive; do not apply the overlay again when using that recipe.\n\nThe recipe expects the original archive in src/third_party_cache/ relative\nto the Mozkey checkout. The exact checkout and build arguments are in\nmanifest.json. Install the platform's normal compiler, CMake and Ninja\nusing the build instructions in that checkout. Run from src/:\n  python build_tools/build_qt.py {' '.join(manifest['qt_build_args'])}\nThe full Mozkey source is also available at\nhttps://github.com/koyasi777/mozkey/tree/{sha}\n\nThe original Qt licenses remain applicable to Qt. The included Mozkey\nbuild scripts have their own notices. The SDK hashes are pre-packaging\nevidence, not a guarantee of identical signed or packaged bytes.\n'''
    with tempfile.TemporaryDirectory(dir=output) as temp:
        tmp = Path(temp) / kit_name
        with zipfile.ZipFile(tmp, 'w', compression=zipfile.ZIP_STORED, allowZip64=True) as z:
            z.write(archive, archive.name)
            z.writestr('README.txt', readme)
            z.writestr('manifest.json', json.dumps(manifest, indent=2) + '\n')
            z.writestr('qyieldcpu.patch', patch)
            z.writestr('overlay/' + HEADER, patched)
            z.write(repo / 'LICENSE', 'MOZKEY-LICENSE.txt')
            for p, data in recipes.items():
                z.writestr(p, data)
        with zipfile.ZipFile(tmp) as z:
            if z.testzip() is not None:
                raise ValueError('Corrupt Qt source kit')
        if dest.exists():
            raise FileExistsError(dest)
        tmp.rename(dest)
    return dest


def bind(repo: Path, version: str, target: str, sha: str, output: Path, package: Path) -> Path:
    source_identity(repo, sha)
    candidate, kit_name = target_names(version, target)
    if package.name != candidate:
        raise ValueError('Unexpected candidate filename')
    kit = output / kit_name
    with zipfile.ZipFile(kit) as z:
        manifest = json.loads(z.read('manifest.json'))
        url, size, expected = pinned_archive(repo / 'src/build_tools/update_deps.py')
        archive_name = url.rsplit('/', 1)[-1]
        if (manifest['qt_archive'] != {'url': url, 'name': archive_name,
                                      'size': size, 'sha256': expected}
                or z.getinfo(archive_name).file_size != size):
            raise ValueError('Qt source kit archive lock mismatch')
        with z.open(archive_name) as archived:
            if stream_digest(archived) != expected:
                raise ValueError('Qt source kit archive hash mismatch')
        if hashlib.sha256(z.read('overlay/' + HEADER)).hexdigest() != manifest['patched_header_sha256']:
            raise ValueError('Qt source kit overlay hash mismatch')
        for name in RECIPES:
            path = 'src/build_tools/' + name
            if (hashlib.sha256(z.read(path)).hexdigest() != manifest['recipe_sha256'][path]
                    or digest(repo / path) != manifest['recipe_sha256'][path]):
                raise ValueError(f'Qt source kit recipe mismatch: {path}')
    if manifest['sdk_sha256_before_packaging'] != sdk_inventory(repo / 'src/third_party/qt', target):
        raise ValueError('Qt SDK changed after source capture')
    if (manifest['source_commit'], manifest['release_version'], manifest['target'],
            manifest['candidate_filename']) != (sha, version, target, candidate):
        raise ValueError('Qt source kit identity mismatch')
    # Bind identities, not an assertion that the payload is bit-identical to the SDK.
    evidence = {'source_commit': sha, 'release_version': version, 'target': target,
                'candidate_filename': candidate, 'candidate_sha256': digest(package),
                'qt_source_kit_filename': kit.name, 'qt_source_kit_sha256': digest(kit),
                'scope': 'CANDIDATE_AND_SOURCE_KIT_IDENTITY_NOT_RELEASE_APPROVAL'}
    dest = output / 'qt-source-binding.json'
    with dest.open('x', encoding='utf-8', newline='\n') as f:
        json.dump(evidence, f, indent=2)
        f.write('\n')
    return dest


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('action', choices=('capture', 'bind'))
    p.add_argument('--repo', type=Path, default=Path.cwd())
    p.add_argument('--version', required=True)
    p.add_argument('--target', choices=TARGETS, required=True)
    p.add_argument('--sha', required=True)
    p.add_argument('--output', type=Path, required=True)
    p.add_argument('--package', type=Path)
    a = p.parse_args()
    if (a.action == 'bind') != (a.package is not None):
        p.error('--package is required only for bind')
    if a.action == 'capture':
        result = capture(a.repo.resolve(), a.version, a.target, a.sha, a.output.resolve())
    else:
        result = bind(a.repo.resolve(), a.version, a.target, a.sha, a.output.resolve(), a.package.resolve())
    print(f'QT_SOURCE_{a.action.upper()}=PASS {result} SHA256={digest(result)}')


if __name__ == '__main__':
    main()
