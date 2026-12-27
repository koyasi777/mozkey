"""Offline checks against synthetic V10 receipts. Nothing here is executable."""

import contextlib
import copy
import hashlib
import io
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest import mock
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import check_windows_product_offline as audit
import check_no_network_symbols as symbols


def _headers(*, x86=False, normal="KERNEL32.dll", delay=None, marker=b""):
    """A data-only section with import names, no executable code or entry point."""
    data = bytearray(1024)
    data[:2] = b"MZ"
    struct.pack_into("<I", data, 0x3c, 0x80)
    struct.pack_into("<4sHH", data, 0x80, b"PE\0\0", 0x14c if x86 else 0x8664, 1)
    optional = 0x98
    size = 224 if x86 else 240
    struct.pack_into("<H", data, optional - 4, size)
    struct.pack_into("<H", data, optional, 0x10b if x86 else 0x20b)
    directories = optional + (96 if x86 else 112)
    struct.pack_into("<I", data, directories - 4, 16)
    struct.pack_into("<8sIIII", data, optional + size, b".idata", 512, 4096, 512, 512)
    if normal:
        struct.pack_into("<II", data, directories + 8, 0x1000, 40)
        struct.pack_into("<I", data, 512 + 12, 0x10c0)
        data[704:704 + len(normal)] = normal.encode("ascii")
    if delay:
        struct.pack_into("<II", data, directories + 13 * 8, 0x1040, 64)
        struct.pack_into("<II", data, 576, 1, 0x1100)
        data[768:768 + len(delay)] = delay.encode("ascii")
    data[897:897 + len(marker)] = marker  # odd UTF-16 offset
    return bytes(data)


def _store(path, value):
    path.write_text(json.dumps(value), encoding="utf-8")


def _digest(data):
    return hashlib.sha256(data).hexdigest()


def _bindings(layout):
    directories = [
        ["TARGETDIR", "", "SourceDir"],
        ["ProgramFilesFolder", "TARGETDIR", "."],
        ["ProgramFiles64Folder", "TARGETDIR", "."],
        ["MozkeyRoot32", "ProgramFilesFolder", "MOZKEY|Mozkey:."],
        ["MozkeyRoot64", "ProgramFiles64Folder", "Mozkey"],
    ]
    components = []
    for role, rel in layout.items():
        parent = "MozkeyRoot32" if role == "Tip32" else "MozkeyRoot64"
        for part in rel.split("/")[:-1]:
            key = ("D" if parent == "MozkeyRoot64" else parent) + "_" + part
            row = [key, parent, part]
            if row not in directories:
                directories.append(row)
            parent = key
        flags = "0" if role == "Tip32" else "256"
        components.append([role, "", parent, flags, "", "F_" + role])
    components.extend([
        ["SeriesMarker", "", "TARGETDIR", "260", "", "IdProduct"],
        ["PrelaunchProcesses", "", "TARGETDIR", "260", "1 = 0", "RunBroker"],
        ["SysProcs", "", "TARGETDIR", "260", "", "SysServer"],
    ])
    for i, row in enumerate(components, 1):
        row[1] = "{" + str(uuid.UUID(int=i)).upper() + "}"
    ids = {row[0]: row[1] for row in components}
    digest = _digest(json.dumps(ids, sort_keys=True, separators=(",", ":")).encode())
    return directories, components, digest


class ProductFixture:
    """Reproduce only the fields used by the static audit, never an MSI."""

    def __init__(self, root, variant="medium", overrides=None):
        self.root = root
        self.product = root / "product"
        self.product.mkdir()
        self.inputs = root / "product-inputs"
        self.manifest_path = root / "product-inputs.json"
        self.report_path = self.product / "report.json"
        self.layout = audit.layout(variant)
        directories, components, self.component_lock = _bindings(self.layout)
        count = len(self.layout)
        self.manifest = dict(arch="x64", variant=variant, sha256={})
        self.report = dict(
            variant=variant, status="PASS", files=count, components=count + 3,
            registry_rows=13, sequences=5, tip_exports=4, upgrade_code=audit.SERIES,
            development_only=True, shipping_allowed=False, install_sessions=0,
            firewall_activation="NOT_AUTHORED", tsf_activation="NOT_AUTHORED",
            prelaunch="DISABLED", service_start="DISABLED", rollback="NOT_TESTED",
            shared_family_removal=False, profile_import="MANUAL_ONLY",
            payload={}, artifacts=[])
        files = []
        for i, (role, name) in enumerate(self.layout.items(), 1):
            path = self.inputs / name
            path.parent.mkdir(parents=True, exist_ok=True)
            data = role.encode("ascii")
            if path.suffix in (".dll", ".exe"):
                data = _headers(x86=role == "Tip32")
            if role == "ZenzScorer":
                data = _headers(normal="WinHTTP.dll", delay="WS2_32.DLL")
            if role == "ZenzLlamaServer":
                data = _headers(normal="WS2_32.dll")
            data = (overrides or {}).get(role, data)
            path.write_bytes(data)
            self.manifest["sha256"][role] = _digest(data).upper()
            self.report["payload"][role] = dict(sha256=_digest(data), size=len(data))
            files.append(["F_" + role, role, "S|" + path.name, str(len(data)), str(i), "512"])
        previous = None
        for i, version in enumerate(("101.4.1", "101.4.2"), 1):
            stem = "Mozkey-x64-" + version
            product = "{D216259A-2B83-4C54-90B5-01A88902310%d}" % i
            package = "{1AC1BA93-B46B-4801-995B-73D98699B8C%d}" % i
            path = self.product / (stem + ".msi.blocked")
            path.write_bytes(stem.encode("ascii"))
            self.report["artifacts"].append(dict(
                file=path.name, version=version, predecessor=previous,
                product=product, package=package, sha256=_digest(path.read_bytes()),
                cabinet_files=count))
            props = dict(ProductName="Mozkey", Manufacturer="koyasi777", ALLUSERS="1",
                         ProductLanguage="1041", UpgradeCode=audit.SERIES,
                         ProductCode=product, ProductVersion=version,
                         SecureCustomProperties="MOZKEY_OLDER;MOZKEY_SAME_OR_NEWER")
            self.tables_path = self.product / (stem + ".tables.json")
            self.tables = dict(Template="x64;1041", PackageCode=package,
                               Directory=directories, Component=components,
                               Property=list(props.items()), File=files)
            _store(self.tables_path, self.tables)
            previous = product
        _store(self.report_path, self.report)
        _store(self.manifest_path, self.manifest)


class ProductOfflineTest(unittest.TestCase):
    def fixture(self, variant="medium", **overrides):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        return ProductFixture(Path(folder.name), variant, overrides)

    def check_run(self, fixture, *, pin=True, model_pin=True, success=False):
        # Test-local pins for the synthetic names, inert data and component IDs.
        expected = _digest(_headers(normal="WS2_32.dll")) if pin else audit.LLAMA_X64
        model = _digest(b"ZenzModel") if model_pin else audit.NAGAMOCHI_MODEL
        locks = {fixture.report["variant"]: fixture.component_lock}
        output = io.StringIO()
        with mock.patch.multiple(audit, LLAMA_X64=expected, NAGAMOCHI_MODEL=model,
                                 COMPONENT_LOCKS=locks), contextlib.redirect_stdout(output):
            code = audit.main(["--product-run", str(fixture.root)])
        result = json.loads(output.getvalue())
        self.assertEqual(code, 0 if success else 1, result)
        self.assertEqual(result["static"], "MATCH" if success else "INCOMPLETE")
        self.assertIs(result["shipping"], False)
        self.assertEqual(result["runtime"], "NOT_OBSERVED")
        return result

    def test_layout_review_does_not_imply_deployment(self):
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            self.assertEqual(audit.main(["--review-layouts"]), 0)
        plan = json.loads(output.getvalue())
        self.assertNotIn("static", plan)
        self.assertFalse(plan["shipping"])
        self.assertEqual(plan["firewall"], "NOT_AUTHORED")
        for variant, size in (("base", 8), ("nano", 9), ("medium", 9)):
            paths = plan["variants"][variant]["proposed_outbound_paths"]
            self.assertEqual(len(paths), size)
            self.assertEqual(paths["ProfileImport"], "mozkey_profile_import.exe")
            self.assertEqual(paths["ZenzLlamaServer"], "llama-server.exe")
            self.assertEqual(audit.WORKER in paths, variant != "base")

    def test_variants_require_all_pe_and_executables(self):
        for variant, files, exes in (("base", 27, 8), ("nano", 36, 9), ("medium", 41, 9)):
            with self.subTest(variant=variant):
                f = self.fixture(variant)
                result = self.check_run(f, success=True)
                self.assertEqual((result["files"], result["pe"]), (files, exes + 11))
                roles = result["proposed_outbound_roles"]
                self.assertEqual(len(set(roles)), exes)
                self.assertEqual(audit.WORKER in roles, variant != "base")
                self.assertIn("ProfileImport", roles)
                checks = {c["role"]: c for c in result["checks"]}
                self.assertEqual(set(checks), {k for k, p in f.layout.items()
                                               if p.endswith((".exe", ".dll"))})
                self.assertEqual(checks["ZenzScorer"]["network_imports"],
                                 ["winhttp.dll", "ws2_32.dll"])
                self.assertEqual(checks["ZenzLlamaServer"]["network_imports"],
                                 ["ws2_32.dll"])
                self.assertEqual(result["cab"], "NOT_REEXTRACTED")
                self.assertEqual(result["firewall"], "NOT_AUTHORED")

    def test_synthetic_llama_rejected_without_test_pin(self):
        self.assertEqual(self.check_run(self.fixture(), pin=False)["reason"], "llama_pin")

    def test_model_must_match_pin_even_when_receipts_match(self):
        self.assertEqual(self.check_run(self.fixture(), model_pin=False)["reason"], "model_pin")
        self.assertEqual(self.check_run(self.fixture(ZenzModel=b"other"))["reason"], "model_pin")

    def test_both_generations_bind_directories(self):
        f = self.fixture()
        for path in sorted(f.product.glob("*.tables.json")):
            original = json.loads(path.read_bytes())
            for key, column, replacement in (("TARGETDIR", 1, "other"),
                                             ("MozkeyRoot32", 1, "ProgramFiles64Folder"),
                                             ("D_mitsume_medium", 1, "MozkeyRoot64"),
                                             ("D_models", 2, "models|unrelated:models")):
                with self.subTest(path=path.name, key=key):
                    altered = copy.deepcopy(original)
                    row = next(r for r in altered["Directory"] if r[0] == key)
                    row[column] = replacement
                    _store(path, altered)
                    self.check_run(f)
            _store(path, original)

    def test_component_identity_bitness_condition_and_key(self):
        f = self.fixture()
        for key, column, replacement in (("Server", 1, "{FD23488A-2F98-4F08-8EE6-63B6233F8D97}"),
                                         ("Tip32", 2, "MozkeyRoot64"),
                                         ("Tip64", 3, "0"),
                                         ("ProfileImport", 4, "1 = 0"),
                                         ("PrelaunchProcesses", 4, ""),
                                         ("Tool", 5, "F_Broker")):
            with self.subTest(key=key):
                altered = copy.deepcopy(f.tables)
                row = next(r for r in altered["Component"] if r[0] == key)
                row[column] = replacement
                _store(f.tables_path, altered)
                self.check_run(f)

    def test_receipt_rejects_duplicate_or_unbound_rows(self):
        f = self.fixture()
        for table in ("Component", "Directory"):
            rows = f.tables[table]
            for changed in (rows[1:], [*rows, rows[0]], [*rows, ["extra", *rows[0][1:]]]):
                _store(f.tables_path, dict(f.tables, **{table: changed}))
                self.check_run(f)

    def test_pair_guid_must_be_nonzero_canonical_and_distinct_from_components(self):
        f = self.fixture()
        item = f.report["artifacts"][-1]
        for bad in (item["package"].lower(), "{00000000-0000-0000-0000-000000000000}",
                    f.tables["Component"][0][1]):
            item["package"] = bad
            _store(f.report_path, f.report)
            _store(f.tables_path, dict(f.tables, PackageCode=bad))
            self.check_run(f)

    def test_receipt_and_same_size_payload_drift(self):
        f = self.fixture()
        f.manifest["sha256"]["Server"] = "0" * 64
        _store(f.manifest_path, f.manifest)
        self.check_run(f)
        f = self.fixture()
        (f.inputs / f.layout["ProfileImport"]).write_bytes(_headers(marker=b"changed"))
        self.check_run(f)

    def test_missing_role_or_physical_file(self):
        f = self.fixture()
        del f.manifest["sha256"][audit.WORKER]
        _store(f.manifest_path, f.manifest)
        self.check_run(f)
        f = self.fixture()
        (f.inputs / f.layout["Tip32"]).unlink()
        self.check_run(f)

    def test_unexpected_executable_and_duplicate_property(self):
        f = self.fixture("base")
        (f.inputs / "unexpected.exe").write_bytes(b"unused")
        self.check_run(f)
        f = self.fixture("base")
        f.tables["Property"].append(f.tables["Property"][0])
        _store(f.tables_path, f.tables)
        self.check_run(f)

    def test_development_conditions_and_table_counts(self):
        f = self.fixture()
        for key, value in (("shipping_allowed", True), ("firewall_activation", "ACTIVE"),
                           ("profile_import", "AUTO"), ("install_sessions", 1),
                           ("tip_exports", 0), ("components", 0)):
            with self.subTest(key=key):
                _store(f.report_path, dict(f.report, **{key: value}))
                self.check_run(f)

    def test_invalid_pair(self):
        f = self.fixture()
        a, b = f.report["artifacts"]
        for items in ([a], [b, a], [a, dict(b, predecessor=None)],
                      [a, dict(b, file="anything.msi")]):
            _store(f.report_path, dict(f.report, artifacts=items))
            self.check_run(f)
        _store(f.report_path, f.report)
        (f.product / a["file"]).write_bytes(b"other blocked image")
        self.check_run(f)

    def test_table_platform_identity_and_membership(self):
        f = self.fixture()
        rows = f.tables["File"]
        first, other = rows[:2]
        for changes in (dict(Template="arm64;1041"), dict(PackageCode=audit.SERIES),
                        dict(File=rows[1:]), dict(File=[other, *rows[1:]]),
                        dict(File=[[*first[:4], other[4], first[5]], *rows[1:]]),
                        dict(File=[[*first[:5], "8192"], *rows[1:]])):
            _store(f.tables_path, dict(f.tables, **changes))
            self.check_run(f)

    def test_no_casefold_path_aliases(self):
        roles = dict(audit.layout("medium"))
        roles["Renderer"] = roles["Server"].upper()
        with mock.patch.object(audit, "_json", return_value=roles):
            with self.assertRaises(audit.AuditError):
                audit.layout("medium")

    def test_import_filters_and_delay_load_are_role_specific(self):
        for role, data in ((audit.WORKER, _headers(delay="WinHTTP.DLL")),
                           ("ZenzScorer", _headers(normal="WinInet.dll")),
                           ("ProfileImport", _headers(normal="WS2_32.DLL"))):
            with self.subTest(role=role):
                f = self.fixture(**{role: data})
                self.assertEqual(self.check_run(f)["reason"], "imports_" + role)

    def test_exact_name_scorer_exceptions(self):
        for name in ("mozc_zenz_scorer.exe", "MOZKEY_ZENZ_SCORER.EXE"):
            self.assertEqual(audit.imports.forbidden_imports(
                name, {"ws2_32.dll", "winhttp.dll", "dnsapi.dll"}), ["dnsapi.dll"])
        for name in ("other_mozkey_zenz_scorer.exe", "mozkey_zenz_scorer.dll"):
            self.assertEqual(audit.imports.forbidden_imports(name, {"winhttp.dll"}),
                             ["winhttp.dll"])

    def test_invalid_machine_empty_standard_table_and_corrupt_data(self):
        for data in (_headers(), _headers(x86=True, normal=None), b"invalid"):
            self.check_run(self.fixture(Tip32=data))

    def test_marker_ascii_and_odd_offset_utf16(self):
        for marker in (b"TELEMETRY", "telemetry".encode("utf-16le")):
            f = self.fixture(Tool=_headers(marker=marker))
            self.assertEqual(self.check_run(f)["reason"], "marker_Tool")

    def test_source_roots_must_include_workers_and_not_be_empty(self):
        self.assertTrue({"client", "ipc", "server", "mitsume"} <=
                        {p.name for p in symbols.SCAN_ROOTS})
        with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stdout(io.StringIO()):
            root = Path(tmp)
            folder = root / "src/mitsume"
            with mock.patch.object(symbols, "ROOT", root), \
                    mock.patch.object(symbols, "SCAN_ROOTS", [folder]):
                self.assertEqual(symbols.main(), 1)
                folder.mkdir(parents=True)
                source = folder / "test.cc"
                source.write_text("// synthetic", encoding="utf8")
                self.assertEqual(symbols.main(), 0)
                source.write_text("// WinHttpOpen", encoding="utf8")
                self.assertEqual(symbols.main(), 1)

    def test_incomplete_import_tables_require_review(self):
        data = bytearray(_headers(delay="kernel32.dll"))
        for offset, replacement in ((0x98 + 112 + 12, 20), (576, 0)):
            modified = data.copy()
            struct.pack_into("<I", modified, offset, replacement)
            self.check_run(self.fixture(Tool=modified))

    def test_zero_scan_and_both_product_prefixes(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for scanner in (audit.imports, audit.strings):
                with contextlib.redirect_stderr(io.StringIO()):
                    self.assertEqual(scanner.main(["check", "--root", tmp,
                                                  "--require-targets"]), 1)
            names = {"mozc_tool.exe", "mozkey_server.exe", "MOZKEY_TIP32.DLL"}
            for name in names:
                (root / name).write_bytes(b"empty")
            for scanner in (audit.imports, audit.strings):
                self.assertEqual({p.name for p in scanner.collect_targets(root, [])}, names)


if __name__ == "__main__":
    unittest.main()
