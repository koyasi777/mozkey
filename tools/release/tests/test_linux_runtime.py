# Copyright 2027 Mozkey contributors
# SPDX-License-Identifier: BSD-3-Clause
import hashlib
import importlib.util
from pathlib import Path
import tempfile
import unittest

spec = importlib.util.spec_from_file_location(
    "runtime", Path(__file__).resolve().parents[1] / "verify_linux_runtime.py")
runtime = importlib.util.module_from_spec(spec)
spec.loader.exec_module(runtime)


class TestRuntime(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.files = [self.root / name for name in ("host", "ng", "ms")]
        for manifest, paths in zip(self.files, [
                {runtime.SERVER}, runtime.NAGA, runtime.MITSUME]):
            lines = []
            for name in sorted(paths):
                path = self.root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                data = name.encode()
                path.write_bytes(data)
                path.chmod(0o755 if name in runtime.PROGRAMS else 0o644)
                lines.append(f"{hashlib.sha256(data).hexdigest()}  {name}\n")
            manifest.write_text("".join(lines))

    def check(self):
        return runtime.verify(self.root, *self.files)

    def desktop(self, ibus, arch):
        programs = {runtime.SERVER, "usr/lib/mozkey/mozc_tool",
                    "usr/lib/mozkey/mozc_renderer"}
        configs = set()
        if ibus:
            programs.add("usr/lib/ibus-mozkey/ibus-engine-mozkey")
            configs.add("usr/share/ibus/component/mozkey.xml")
        if arch:
            programs.add(f"usr/lib/{arch}/fcitx5/fcitx5-mozkey.so")
            configs.update({"usr/share/fcitx5/addon/mozkey.conf",
                            "usr/share/fcitx5/inputmethod/mozkey.conf"})
        manifest = self.root / "desktop"
        with manifest.open("w") as stream:
            for name in sorted(programs | configs):
                path = self.root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(name.encode())
                path.chmod(0o755 if name in programs else 0o644)
                print(hashlib.sha256(name.encode()).hexdigest(), name,
                      sep="  ", file=stream)
        return dict(desktop=manifest, ibus=ibus, fcitx5=arch)

    def test_desktop_rejects_stale_programs_but_allows_shared_neighbors(self):
        options = self.desktop(True, runtime.MULTIARCH[0])
        for name in ("usr/share/ibus/component/mozc.xml",
                     "usr/lib/x86_64-linux-gnu/fcitx5/mozc.so"):
            (self.root / name).touch()
        for directory in (runtime.BASE, "usr/lib/ibus-mozkey"):
            old = self.root / directory / "retired"
            old.touch()
            with self.assertRaisesRegex(ValueError, "Unexpected desktop entry"):
                runtime.verify(self.root, *self.files, **options)
            old.unlink()
        self.assertEqual(runtime.verify(self.root, *self.files, **options), 26)

    def test_optional_worker_must_match_target_and_package(self):
        arch = "x86_64-linux-gnu"
        def verify():
            return runtime.verify(self.root, *self.files,
                                  avx2=True, architecture=arch)
        with self.assertRaisesRegex(ValueError, "Incomplete"):
            verify()
        path = self.root / runtime.AVX2
        path.write_bytes(b"extra")
        path.chmod(0o755)
        with self.assertRaisesRegex(ValueError, "Unexpected package"):
            self.check()
        with self.files[1].open("a") as out:
            out.write(f"{hashlib.sha256(b'extra').hexdigest()}  {runtime.AVX2}\n")
        for target in (None, "aarch64-linux-gnu"):
            with self.assertRaisesRegex(ValueError, "explicit x86"):
                runtime.verify(self.root, *self.files, avx2=True, architecture=target)
        for manifest in self.files:
            entries = []
            for line in manifest.read_text().splitlines():
                name = line[66:]
                file = self.root / name
                if file.stat().st_mode & 0o111:
                    data = bytearray(64)
                    data[:7] = b"\x7fELF\x02\x01\x01"
                    data[16:21] = bytes([3, 0, 62, 0, 1])
                    data[52] = 64
                    file.write_bytes(data + name.encode())
                entries.append(f"{hashlib.sha256(file.read_bytes()).hexdigest()}  {name}\n")
            manifest.write_text("".join(entries))
        self.assertEqual(verify(), 20)
        path.chmod(0o644)
        with self.assertRaisesRegex(ValueError, "mode"):
            verify()

    def test_elf_target_checks_each_manifest_even_with_valid_digests(self):
        def elf(machine):
            header = bytearray(64)
            header[:7] = b"\x7fELF\x02\x01\x01"
            header[16:21] = bytes([3, 0, machine, 0, 1])
            header[52] = 64
            return header

        for arch, machine in [("x86_64-linux-gnu", 62), ("aarch64-linux-gnu", 183)]:
            options = self.desktop(True, arch)
            def install(mixed=None):
                for manifest in [*self.files, options["desktop"]]:
                    lines = []
                    for line in manifest.read_text().splitlines():
                        path = line[66:]
                        item = self.root / path
                        if item.stat().st_mode & 0o111:
                            item.write_bytes(elf(245 if path == mixed else machine))
                        digest = hashlib.sha256(item.read_bytes()).hexdigest()
                        lines.append(f"{digest}  {path}\n")
                    manifest.write_text("".join(lines))
                return runtime.verify(self.root, *self.files, architecture=arch, **options)
            self.assertEqual(install(), 26)
            for path in sorted(runtime.PROGRAMS | {runtime.IBUS,
                    f"usr/lib/{arch}/fcitx5/fcitx5-mozkey.so"}):
                with self.subTest(path=path), self.assertRaisesRegex(ValueError, "ELF target"):
                    install(path)

    def test_elf_header_rejects_wrong_class_order_size_or_plugin_kind(self):
        arch = "x86_64-linux-gnu"
        header = bytearray(64)
        header[:7] = b"\x7fELF\x02\x01\x01"
        header[16:21] = bytes([2, 0, 62, 0, 1])
        header[52] = 64
        runtime.check_target(header, arch, "tool")
        with self.assertRaises(ValueError):
            runtime.check_target(header, arch, "plugin.so")
        for offset in (0, 4, 5, 6, 16, 20, 52):
            broken = header.copy()
            broken[offset] = 0
            with self.assertRaises(ValueError):
                runtime.check_target(broken, arch, "tool")

    def test_desktop_combinations(self):
        for arch in runtime.MULTIARCH:
            for ibus, fcitx, count in [(True, None, 23), (False, arch, 24),
                                       (True, arch, 26)]:
                self.assertEqual(runtime.verify(
                    self.root, *self.files, **self.desktop(ibus, fcitx)), count)

    def test_desktop_requires_explicit_selection_and_complete_input(self):
        options = self.desktop(True, None)
        for args in [dict(ibus=True), dict(desktop=options["desktop"]),
                     dict(options, fcitx5="../lib"), dict(options, fcitx5=runtime.MULTIARCH[0])]:
            with self.assertRaises(ValueError):
                runtime.verify(self.root, *self.files, **args)

    def test_rejects_mixed_registration_and_mixed_server(self):
        options = self.desktop(True, runtime.MULTIARCH[0])
        component = self.root / runtime.IBUS_COMPONENT
        component.write_bytes(b"prior registration")
        with self.assertRaisesRegex(ValueError, "Build mismatch"):
            runtime.verify(self.root, *self.files, **options)
        options = self.desktop(True, None)
        manifest = options["desktop"]
        manifest.write_text(manifest.read_text().replace(
            hashlib.sha256(runtime.SERVER.encode()).hexdigest(), "0" * 64))
        with self.assertRaisesRegex(ValueError, "manifests differ"):
            runtime.verify(self.root, *self.files, **options)

    def test_rejects_redirected_registration_parent(self):
        options = self.desktop(False, runtime.MULTIARCH[0])
        share = self.root / "usr/share"
        share.rename(self.root / "other")
        share.symlink_to(self.root / "other", target_is_directory=True)
        with self.assertRaisesRegex(ValueError, "directory"):
            runtime.verify(self.root, *self.files, **options)

    def test_full_nano_and_unrelated_tool(self):
        (self.root / runtime.BASE / "mozc_tool").touch()
        self.assertEqual(self.check(), 19)
        with self.assertRaises(ValueError):
            runtime.verify(self.root, *self.files, medium=True)

    def test_host_from_different_build(self):
        (self.root / runtime.SERVER).write_bytes(b"old")
        with self.assertRaisesRegex(ValueError, "Build mismatch"):
            self.check()

    def test_retired_model(self):
        (self.root / runtime.MS / "medium").mkdir()
        with self.assertRaisesRegex(ValueError, "Unexpected"):
            self.check()

    def test_replaced_directory(self):
        path = self.root / runtime.NG / "models"
        other = path.rename(self.root / "other")
        path.symlink_to(other)
        with self.assertRaisesRegex(ValueError, "directory"):
            self.check()

    def test_changed_mode(self):
        (self.root / runtime.NG / "llama-server").chmod(0o775)
        with self.assertRaisesRegex(ValueError, "mode"):
            self.check()

    def test_duplicate_and_partial(self):
        path = self.files[2]
        data = path.read_text()
        for invalid in (data + data, data.splitlines()[0], data.replace("nano/", "../")):
            path.write_text(invalid)
            with self.assertRaises(ValueError):
                self.check()
