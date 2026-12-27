#!/usr/bin/env python3
"""Static x64 product checks for one completed, blocked V10/10.1 run.

Read only. Check both recorded File, Component and Directory tables, package
hashes, payload copies and per-role import/marker policy. Do not launch payloads,
parse CABs again, read the user's profile or invoke the installer.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import stat
import sys
import uuid

import check_no_network_imports as imports
import check_no_network_strings as strings

SIZES = {"base": 27, "nano": 36, "medium": 41}
VERSIONS = ("101.4.1", "101.4.2")
SERIES = "{C1F0103D-1B32-4399-BBEA-072C5315ED5A}"
# Only this approved local runtime gets its own policy. No generic DLL exception.
LLAMA_X64 = "35b953c97f870cbd7426dc865783be36090f841c273ae779bd098e9f080f3735"
NAGAMOCHI_MODEL = "bac5d6a0e9dd3a110c51b242eb9239f278e1bf8a5747a8611de8b0af9743c05c"
# V10/10.1 product_payload.design_for_product() plus generate_identity.layout(),
# x64 release Component map (role -> GUID). See canonical encoding below.
COMPONENT_LOCKS = {
    "base": "65d80584fabe8a47f864803022b36fc456cdae335923c0b40f938ea0eefe15d6",
    "nano": "618d7e3747a080380839f654a6d6bde906218f8c130128084d417592cbafbe19",
    "medium": "7c9775a9564e9d4e3202803e9c7e786fa38f78a8829863da573c71546fcd3016",
}
REGISTRY_KEYS = {"SeriesMarker": "IdProduct", "PrelaunchProcesses": "RunBroker",
                 "SysProcs": "SysServer"}
WORKER = "Mitsumemozkey_mitsume_worker_exe"
RULE_ROLES = {"Server", "Broker", "Renderer", "Tool", "CacheService",
              "ZenzScorer", "ZenzLlamaServer", "ProfileImport"}
POLICY = Path(__file__).with_name("windows_product_x64_v10.json")


class AuditError(ValueError):
    pass


def need(condition, code):
    if not condition:
        raise AuditError(code)


def _unique(pairs):
    obj = dict(pairs)
    need(len(obj) == len(pairs), "duplicate_field")
    return obj


def _check(path, *, directory=False):
    s = path.lstat()
    kind = stat.S_ISDIR if directory else stat.S_ISREG
    need(kind(s.st_mode) and not getattr(s, "st_file_attributes", 0) & 0x400
         and (directory or s.st_nlink == 1), "unexpected_file_type")
    return s


def _json(path):
    need(_check(path).st_size <= 4 * 1024 * 1024, "oversized_report")
    return json.loads(path.read_bytes(), object_pairs_hook=_unique)


def _sha(path):
    need(0 < _check(path).st_size <= 2**31, "size")
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def layout(variant):
    """An independent review baseline, not an installer generator."""
    need(variant in SIZES, "unsupported_variant")
    roles = {k: p for k, p in _json(POLICY).items()
             if not ((k.startswith("Mitsume") and variant == "base")
                     or (k.startswith("Mitsumemedium") and variant != "medium"))}
    need(len(roles) == SIZES[variant] == len({p.lower() for p in roles.values()}),
         "reviewed_layout")
    for rel in roles.values():
        parts = PurePosixPath(rel).parts
        need(parts and not rel.startswith("/") and not {".", ".."}.intersection(parts)
             and ":" not in rel and "\\" not in rel, "layout_path")
    exes = {role for role, rel in roles.items() if rel.endswith(".exe")}
    expected = RULE_ROLES | ({WORKER} if variant != "base" else set())
    need(exes == expected, "unclassified_executable")
    return roles


def review_layouts():
    """Emit proposals for review without reading or creating any MSI artifacts."""
    variants = {}
    for variant in SIZES:
        roles = layout(variant)
        variants[variant] = {
            "files": len(roles),
            "expected_pe": sum(p.endswith((".exe", ".dll")) for p in roles.values()),
            "proposed_outbound_paths": {k: v for k, v in sorted(roles.items())
                                        if v.endswith(".exe")},
        }
    return {"review": "V10_X64_LAYOUT_ONLY", "variants": variants,
            "firewall": "NOT_AUTHORED", "runtime": "NOT_OBSERVED", "shipping": False}


def _inventory(root, expected):
    files = set()
    dirs = {str(p) for rel in expected for p in PurePosixPath(rel).parents}
    def walk(folder):
        _check(folder, directory=True)
        for item in folder.iterdir():
            name = item.relative_to(root).as_posix()
            if name in dirs:
                walk(item)
            else:
                need(name in expected and name not in files, "unexpected_entry")
                _check(item)
                files.add(name)
    walk(root)
    need(files == expected, "missing_payload")


def _guid(value):
    need(isinstance(value, str) and len(value) == 38, "guid")
    parsed = uuid.UUID(value)
    need(parsed.int and value == "{" + str(parsed).upper() + "}", "guid")
    return value


def _longname(value):
    # MSI target short|long, optionally followed by :source.
    return value.split(":", 1)[0].rsplit("|", 1)[-1]


def _bindings(tables, roles, variant):
    dirs = _unique([(key, (parent, _longname(name)))
                   for key, parent, name in tables["Directory"]])
    standard = {"ProgramFilesFolder", "ProgramFiles64Folder"}
    need(dirs.get("TARGETDIR") == ("", "SourceDir")
         and all(dirs[key][0] == "TARGETDIR" for key in standard), "standard_dirs")
    expected = {"MozkeyRoot32": ("ProgramFilesFolder", "Mozkey"),
                "MozkeyRoot64": ("ProgramFiles64Folder", "Mozkey")}
    components = _unique([(key, fields) for key, *fields in tables["Component"]])
    need(components.keys() == roles.keys() | REGISTRY_KEYS.keys(), "component_set")
    ids = {role: _guid(row[0]) for role, row in components.items()}
    encoded = json.dumps(ids, sort_keys=True, separators=(",", ":")).encode()
    need(hashlib.sha256(encoded).hexdigest() == COMPONENT_LOCKS[variant], "component_ids")
    for role, key in REGISTRY_KEYS.items():
        condition = "1 = 0" if role == "PrelaunchProcesses" else ""
        need(components[role][1:] == ["TARGETDIR", "260", condition, key],
             "registry_binding")
    for role, rel in roles.items():
        parent = "MozkeyRoot32" if role == "Tip32" else "MozkeyRoot64"
        parts = PurePosixPath(rel).parts
        for i, name in enumerate(parts[:-1], 1):
            key = "D_" + "_".join(parts[:i])
            expected[key] = (parent, name)
            parent = key
        flags = "0" if role == "Tip32" else "256"
        need(components[role][1:] == [parent, flags, "", "F_" + role], "component_binding")
    need(dirs.keys() == expected.keys() | standard | {"TARGETDIR"}
         and all(dirs[key] == pair for key, pair in expected.items()), "directory_binding")
    return set(ids.values())


def _pair(product, report, roles):
    items = report["artifacts"]
    need(len(items) == len(VERSIONS), "pair_size")
    ids = {SERIES}
    reserved = set()
    previous = None
    for version, item in zip(VERSIONS, items):
        stem = "Mozkey-x64-" + version
        filename = stem + ".msi.blocked"
        need(item["version"] == version and item["file"] == filename
             and item["predecessor"] == previous and item["cabinet_files"] == len(roles)
             and _sha(product / filename) == item["sha256"], "pair_receipt")
        previous = _guid(item["product"])
        ids.update((previous, _guid(item["package"])))
        tables = _json(product / (stem + ".tables.json"))
        need(tables["PackageCode"] == item["package"]
             and tables["Template"].lower() == "x64;1041", "package_id")
        reserved.update(_bindings(tables, roles, report["variant"]))
        properties = _unique(tables["Property"])
        need(properties["ProductCode"] == previous and properties["ProductVersion"] == version
             and properties["UpgradeCode"] == SERIES
             and properties["ProductName"] == "Mozkey" and properties["ALLUSERS"] == "1"
             and properties["Manufacturer"] == "koyasi777"
             and properties["ProductLanguage"] == "1041", "product_id")
        seen = set()
        for key, role, name, size, _sequence, attrs in tables["File"]:
            need(role in roles and role not in seen and key == "F_" + role
                 and _longname(name) == PurePosixPath(roles[role]).name
                 and int(attrs) & 512 and not int(attrs) & 8192
                 and int(size) == report["payload"][role]["size"], "file_binding")
            seen.add(role)
        need(seen == set(roles) and sorted(int(row[4]) for row in tables["File"])
             == list(range(1, len(roles) + 1)), "file_membership")
    need(len(ids) == 5 and ids.isdisjoint(reserved), "pair_id")


def _inspect_pe(role, path, digest):
    need(_check(path).st_size <= 256 * 1024 * 1024, "oversized_pe")
    imported = imports.read_imported_dlls(path, expected_machine=(
        0x14C if role == "Tip32" else 0x8664))
    if role == "ZenzLlamaServer":
        need(digest == LLAMA_X64, "llama_pin")
        # This executable has a local HTTP listener. Report its network
        # dependencies separately, never relax checks on the other roles.
    else:
        need(not imports.forbidden_imports(path.name, imported), "imports_" + role)
    network = sorted(imported & imports.FORBIDDEN_DLLS)
    markers = tuple(t.lower() for t in strings.decode_binary(path))
    need(not strings.find_markers(markers, strings.HARD_DENY_STRINGS), "marker_" + role)
    need(_sha(path) == digest, "changed_during_scan")
    return {"role": role, "network_imports": network,
            "review": strings.find_markers(markers, strings.REPORT_ONLY_STRINGS)}


def audit(root):
    root = Path(os.path.abspath(root))
    for parent in [*reversed(root.parents), root]:
        _check(parent, directory=True)
    product = root / "product"
    _check(product, directory=True)
    report = _json(product / "report.json")
    manifest = _json(root / "product-inputs.json")
    variant = report["variant"]
    roles = layout(variant)
    need(report["status"] == "PASS" and report["development_only"] is True
         and report["shipping_allowed"] is False and report["install_sessions"] == 0
         and report["firewall_activation"] == report["tsf_activation"] == "NOT_AUTHORED"
         and report["prelaunch"] == report["service_start"] == "DISABLED"
         and report["shared_family_removal"] is False and report["rollback"] == "NOT_TESTED"
         and report["profile_import"] == "MANUAL_ONLY" and report["upgrade_code"] == SERIES,
         "build_only_contract")
    need(manifest["arch"] == "x64" and manifest["variant"] == variant
         and report["files"] == len(roles) and report["components"] == len(roles) + 3
         and report["registry_rows"] == 13 and report["sequences"] == 5
         and report["tip_exports"] == 4
         and report["payload"].keys() == manifest["sha256"].keys() == roles.keys(),
         "role_membership")
    folder = root / "product-inputs"
    _inventory(folder, set(roles.values()))
    _pair(product, report, roles)
    scans = []
    for role, rel in sorted(roles.items()):
        path = folder / rel
        entry = report["payload"][role]
        need(_check(path).st_size == entry["size"]
             and _sha(path) == entry["sha256"] == manifest["sha256"][role].lower(),
             "payload_receipt_" + role)
        if role == "ZenzModel":
            need(entry["sha256"] == NAGAMOCHI_MODEL, "model_pin")
        if path.suffix.lower() in (".dll", ".exe"):
            scans.append(_inspect_pe(role, path, entry["sha256"]))
    _inventory(folder, set(roles.values()))
    intended = sorted(k for k, path in roles.items() if path.endswith(".exe"))
    return {"static": "MATCH", "x64_variant": variant, "files": len(roles),
            "pe": len(scans), "checks": scans, "proposed_outbound_roles": intended,
            "cab": "NOT_REEXTRACTED", "runtime": "NOT_OBSERVED",
            "firewall": "NOT_AUTHORED", "shipping": False}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--product-run", type=Path)
    source.add_argument("--review-layouts", action="store_true")
    args = parser.parse_args(argv)
    try:
        result = review_layouts() if args.review_layouts else audit(args.product_run)
    except (OSError, ValueError, TypeError, AttributeError, KeyError,
            IndexError, RuntimeError, OverflowError) as exc:
        message = str(exc) if isinstance(exc, AuditError) else type(exc).__name__
        print(json.dumps({"static": "INCOMPLETE", "reason": message,
                          "runtime": "NOT_OBSERVED", "shipping": False}))
        return 1
    print(json.dumps(result, sort_keys=True))
    return 0


if __name__ == "__main__":
    sys.exit(main())
