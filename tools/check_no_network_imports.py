#!/usr/bin/env python3
# Copyright 2026
#
# Fails if Mozc Windows runtime binaries import networking-related DLLs.
#
# This script does not require llvm-objdump or dumpbin. It parses the PE import
# table directly with Python.
#
# Usage:
#   python tools/check_no_network_imports.py --root src/bazel-bin
#   python tools/check_no_network_imports.py path/to/mozc_server.exe ...

from __future__ import annotations

import argparse
from pathlib import Path
import re
import struct
import sys


FORBIDDEN_DLLS = {
    "ws2_32.dll",
    "mswsock.dll",
    "winhttp.dll",
    "wininet.dll",
    "urlmon.dll",
    "websocket.dll",
    "webio.dll",
    "dnsapi.dll",
    "iphlpapi.dll",
    "rasapi32.dll",
    "rasman.dll",
    "rtutils.dll",
}

ALLOWED_FORBIDDEN_DLLS_BY_BINARY = {
    # Narrow exception for the Windows Zenz scorer only:
    # - WinHTTP requests go to the bundled llama-server on 127.0.0.1.
    # - Winsock binds 127.0.0.1:0 to obtain a non-fixed local port.
    # Other Mozc runtime binaries and other networking DLLs remain denied.
    # Imports alone do not prove endpoint restrictions: retain runtime E2E audits.
    "mozc_zenz_scorer.exe": {
        "winhttp.dll",
        "ws2_32.dll",
    },
    "mozkey_zenz_scorer.exe": {
        "winhttp.dll",
        "ws2_32.dll",
    },
}

RUNTIME_BINARY_PATTERN = re.compile(r"^(?:mozc|mozkey_).*\.(exe|dll)$", re.IGNORECASE)


class PEFormatError(ValueError):
    pass


def read_u16(data: bytes, offset: int) -> int:
    if offset + 2 > len(data):
        raise PEFormatError(f"u16 read out of range: {offset}")
    return struct.unpack_from("<H", data, offset)[0]


def read_u32(data: bytes, offset: int) -> int:
    if offset + 4 > len(data):
        raise PEFormatError(f"u32 read out of range: {offset}")
    return struct.unpack_from("<I", data, offset)[0]


def read_c_string(data: bytes, offset: int) -> str:
    if offset < 0 or offset >= len(data):
        raise PEFormatError(f"string offset out of range: {offset}")

    end = data.find(b"\x00", offset)
    if end < 0:
        raise PEFormatError(f"unterminated string at offset: {offset}")

    try:
        name = data[offset:end].decode("ascii")
    except UnicodeDecodeError as exc:
        raise PEFormatError("invalid import name") from exc
    if not name or any(c in name for c in ("/", "\\", ":")):
        raise PEFormatError("expected import base name")
    return name


def parse_sections(
    data: bytes,
    section_table_offset: int,
    number_of_sections: int,
) -> list[dict[str, int]]:
    sections: list[dict[str, int]] = []

    for i in range(number_of_sections):
        offset = section_table_offset + i * 40
        if offset + 40 > len(data):
            raise PEFormatError("section table is truncated")

        virtual_size = read_u32(data, offset + 8)
        virtual_address = read_u32(data, offset + 12)
        size_of_raw_data = read_u32(data, offset + 16)
        pointer_to_raw_data = read_u32(data, offset + 20)

        sections.append(
            {
                "virtual_size": virtual_size,
                "virtual_address": virtual_address,
                "size_of_raw_data": size_of_raw_data,
                "pointer_to_raw_data": pointer_to_raw_data,
            }
        )

    return sections


def rva_to_file_offset(rva: int, sections: list[dict[str, int]]) -> int:
    for section in sections:
        va = section["virtual_address"]
        raw_size = section["size_of_raw_data"]
        span = raw_size

        if va <= rva < va + span:
            return section["pointer_to_raw_data"] + (rva - va)

    raise PEFormatError(f"RVA not found in sections: 0x{rva:x}")


def read_imported_dlls(path: Path, *, expected_machine: int | None = None) -> set[str]:
    data = path.read_bytes()

    if len(data) < 0x40:
        raise PEFormatError("file is too small")

    if data[0:2] != b"MZ":
        raise PEFormatError("missing MZ header")

    pe_offset = read_u32(data, 0x3C)

    if pe_offset + 4 > len(data):
        raise PEFormatError("PE header offset out of range")

    if data[pe_offset:pe_offset + 4] != b"PE\x00\x00":
        raise PEFormatError("missing PE signature")

    coff_offset = pe_offset + 4
    number_of_sections = read_u16(data, coff_offset + 2)
    size_of_optional_header = read_u16(data, coff_offset + 16)

    optional_header_offset = coff_offset + 20
    optional_header_end = optional_header_offset + size_of_optional_header

    if optional_header_end > len(data):
        raise PEFormatError("optional header is truncated")

    magic = read_u16(data, optional_header_offset)

    if magic == 0x10B:
        # PE32
        data_directory_offset = optional_header_offset + 96
    elif magic == 0x20B:
        # PE32+
        data_directory_offset = optional_header_offset + 112
    else:
        raise PEFormatError(f"unknown optional header magic: 0x{magic:x}")

    if expected_machine is not None:
        machine = read_u16(data, coff_offset)
        if machine != expected_machine or (machine == 0x14C) != (magic == 0x10B):
            raise PEFormatError("unexpected PE architecture")
    if data_directory_offset > optional_header_end:
        raise PEFormatError("missing directory count")
    count = read_u32(data, data_directory_offset - 4)
    if data_directory_offset + count * 8 > optional_header_end:
        raise PEFormatError("truncated directories")
    sections = parse_sections(data, optional_header_end, number_of_sections)
    for section in sections:
        if section["pointer_to_raw_data"] + section["size_of_raw_data"] > len(data):
            raise PEFormatError("truncated section")
    imported: set[str] = set()
    # PE/COFF data directories: import and delay import. Older VA-based
    # delay descriptors are not supported and require separate review.
    for index, stride, name_field in ((1, 20, 12), (13, 32, 4)):
        if index >= count:
            continue
        entry = data_directory_offset + index * 8
        rva, size = read_u32(data, entry), read_u32(data, entry + 4)
        if not rva and not size:
            continue
        if not rva or size < stride or size > len(data):
            raise PEFormatError("invalid import directory")
        for relative in range(0, size - stride + 1, stride):
            start = rva_to_file_offset(rva + relative, sections)
            end = rva_to_file_offset(rva + relative + stride - 1, sections)
            if end != start + stride - 1 or end >= len(data):
                raise PEFormatError("truncated import descriptor")
            if not any(data[start:end + 1]):
                break
            if index == 13 and read_u32(data, start) != 1:
                raise PEFormatError("unsupported delay import format")
            name_rva = read_u32(data, start + name_field)
            name_offset = rva_to_file_offset(name_rva, sections)
            name = read_c_string(data, name_offset)
            if rva_to_file_offset(name_rva + len(name), sections) != name_offset + len(name):
                raise PEFormatError("invalid import name span")
            imported.add(name.lower())
        else:
            raise PEFormatError("missing import terminator")
    if expected_machine is not None and not imported:
        raise PEFormatError("expected imports for this product role")
    return imported


def collect_targets(root: Path, explicit_paths: list[Path]) -> list[Path]:
    if explicit_paths:
        return explicit_paths

    if not root.exists():
        return []

    targets: list[Path] = []

    for path in root.rglob("*"):
        if not path.is_file():
            continue

        # Skip Bazel runfiles duplicates such as:
        #   mozc_tool.exe.runfiles\_main\gui\tool\mozc_tool.exe
        if any(part.endswith(".runfiles") for part in path.parts):
            continue

        if not RUNTIME_BINARY_PATTERN.match(path.name):
            continue

        targets.append(path)

    return sorted(targets)


def forbidden_imports(binary_name: str, imported_dlls: set[str]) -> list[str]:
    """Reject network DLLs except explicit, binary-scoped local-only dependencies."""
    allowed = ALLOWED_FORBIDDEN_DLLS_BY_BINARY.get(binary_name.lower(), set())
    return sorted((imported_dlls & FORBIDDEN_DLLS) - allowed)


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "paths",
        nargs="*",
        type=Path,
        help="Explicit .exe/.dll files to inspect.",
    )
    parser.add_argument(
        "--root",
        type=Path,
        default=Path("src") / "bazel-bin",
        help="Root directory to recursively scan when no explicit paths are given.",
    )
    parser.add_argument(
        "--require-targets", action="store_true",
        help="Treat an empty scan as a failure (required artifact checks).",
    )
    args = parser.parse_args(argv[1:])

    targets = collect_targets(args.root, args.paths)

    if not targets:
        if args.require_targets:
            print("[NO_NETWORK_IMPORT_CHECK_FAILED] No targets", file=sys.stderr)
            return 1
        print(f"[NO_NETWORK_IMPORT_CHECK_SKIPPED] No targets found under {args.root}")
        return 0

    failed = False

    for path in targets:
        if not path.exists():
            print(f"[NO_NETWORK_IMPORT_MISSING] {path}", file=sys.stderr)
            failed = True
            continue

        try:
            imported = read_imported_dlls(path)
        except PEFormatError as e:
            print(f"[NO_NETWORK_IMPORT_ERROR] {path}: {e}", file=sys.stderr)
            failed = True
            continue
        except OSError as e:
            print(f"[NO_NETWORK_IMPORT_ERROR] {path}: {e}", file=sys.stderr)
            failed = True
            continue

        forbidden = forbidden_imports(path.name, imported)

        if forbidden:
            failed = True
            print(f"[NO_NETWORK_IMPORT_VIOLATION] {path}", file=sys.stderr)
            for dll in forbidden:
                print(f"  - {dll}", file=sys.stderr)
        else:
            print(f"[NO_NETWORK_IMPORT_OK] {path}")

    if failed:
        print("[NO_NETWORK_IMPORT_CHECK_FAILED]")
        return 1

    print("[NO_NETWORK_IMPORT_CHECK_PASSED]")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
