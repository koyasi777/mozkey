# Copyright 2026 Mozkey contributors
# SPDX-License-Identifier: BSD-3-Clause

"""Build notices from the same pinned inputs as the scoring worker."""

import hashlib
import io
import os
from pathlib import Path, PurePosixPath
import re
import tarfile

NAME = "Mitsume-notices.txt"
# The pinned v4 lock has 16 registry packages, including build-time macros.
# Review sources and their license terms again when this changes.
LOCK_SHA = "b69f886b2ffad7dc45df9a15288f520285a81a7b895fc1864b0cfabc696a82cf"
KLEIDIAI = "c80157210987eedaab2509638ef5e15950c53a8c"


def packages(lock):
    if hashlib.sha256(lock).hexdigest() != LOCK_SHA:
        raise ValueError("Review changed Mitsume Cargo.lock and dependency licenses")
    rows = re.findall(
        r'^name = "([\w-]+)"\nversion = "([^"]+)"\n'
        r'source = "registry\+https://github.com/rust-lang/crates.io-index"\n'
        r'checksum = "([0-9a-f]{64})"$', lock.decode(), re.M)
    if len(rows) != 16 or len(set(rows)) != 16:
        raise ValueError("Incomplete registry inventory")
    return sorted(rows)


def crate_notices(cache, name, version, checksum):
    # Read the original .crate without extracting it. Cargo can keep separate
    # indexes for sparse and git registries. Trust only the locked bytes.
    key = f"{name}-{version}"
    for path in sorted(cache.glob(f"*/{key}.crate")):
        raw = path.read_bytes()
        if hashlib.sha256(raw).hexdigest() == checksum:
            break
    else:
        raise ValueError(f"Missing or mismatched {key}.crate in {cache}. Run cargo fetch --locked")
    docs = {}
    with tarfile.open(fileobj=io.BytesIO(raw), mode="r:gz") as archive:
        for member in archive:
            p = PurePosixPath(member.name)
            if not member.isfile() or not p.parts or p.parts[0] != key:
                continue
            if not re.match(r"^(licen[sc]e|copying|copyright|notice|unlicense)([._-]|$)",
                            p.name, re.I):
                continue
            text = archive.extractfile(member).read().decode("utf-8-sig").strip()
            if not text:
                raise ValueError(f"Empty {p}")
            docs[str(p.relative_to(key))] = text
    if not any(Path(n).name.upper().startswith(("LICENSE", "LICENCE", "COPYING"))
               for n in docs):
        raise ValueError(f"Missing license text: {key}")
    if name == "unicode-ident" and not any("UNICODE" in n.upper() for n in docs):
        raise ValueError("Missing Unicode license for unicode-ident")
    return [f"Crate: {name} {version}\nhttps://crates.io/crates/{name}/{version}",
            *(f"{key}/{n}\n{docs[n]}" for n in sorted(docs))]


def arm_notices(kai):
    # Preserve actual attributions from the source tree in addition to the
    # generic license templates, including files unused by this CPU.
    holders = set()
    for path in sorted(kai.rglob("*")):
        if not path.is_file() or path.suffix.lower() not in {".h", ".c", ".s", ".inc", ".cpp", ".hpp"}:
            continue
        text = path.read_text(encoding="utf-8")
        lines = re.findall(r"SPDX-FileCopyrightText:[ \t]*([^\r\n]+)", text)
        if "SPDX-License-Identifier: BSD-3-Clause" in text and not lines:
            raise ValueError(f"Review BSD attribution in {path.name}")
        holders.update(line.strip().removesuffix("*/").strip() for line in lines)
    if not holders:
        raise ValueError("No KleidiAI copyright notices")
    return "\n".join(sorted(holders))


def render(src, engine, ggml, nano, medium=None, *, packed=False):
    license_file = Path(__file__).resolve().parents[2] / "LICENSE"
    mozkey, = (section.strip() for section in license_file.read_text(encoding="utf-8")
               .split("\n---\n") if section.strip().startswith("Mozkey contributions ("))
    blocks = [
        "Mozkey / Mitsume — third-party notices",
        f"mitsume-engine (Apache-2.0)\nhttps://github.com/sizumita/mitsume-engine/tree/{engine}\n"
        "Modified by Mozkey contributors. Added direct character LM scoring to "
        "mitsume-ggml/src/lib.rs and a separate worker executable. "
        "The Mozkey additions are under BSD-3-Clause.",
        mozkey,
        f"mitsume-v1-nano (Apache-2.0)\nhttps://huggingface.co/sizumita/mitsume-v1-nano/tree/{nano}\n"
        "Original weights, config and vocabulary only. See nano/LICENSE and nano/README.md.",
        f"ggml (MIT)\nhttps://github.com/ggml-org/ggml/tree/{ggml}\nSee ggml-LICENSE.txt.",
    ]
    if medium:
        conversion = (
            "Modified by Mozkey contributors. Pruner omitted, 96 CharLM matrices "
            "converted to block-64 INT8 with F16 maxima (mozkey-direct-q8-b64-v1). "
            "Added loaders to mitsume-ggml/cpp/direct_charlm_sme2.hpp and "
            "mitsume-ggml/cpp/ggml_charlm.cpp. "
            "Config and vocabulary unchanged. " if packed else
            "Original weights, config and vocabulary. Q8_0 at load time. "
        )
        blocks.append(f"mitsume-v1-medium (Apache-2.0)\n"
                      f"https://huggingface.co/sizumita/mitsume-v1-medium/tree/{medium}\n"
                      f"{conversion}"
                      "See medium/LICENSE and medium/README.md.")
    for base in (src, src / "third_party/ggml"):
        for file in sorted(base.glob("NOTICE*")):
            if file.is_file():
                blocks.append(file.read_text(encoding="utf-8"))
    arm = src / "third_party/kleidiai"
    if (arm / "kai").is_dir():
        blocks.append(f"KleidiAI\nhttps://github.com/ARM-software/kleidiai/tree/{KLEIDIAI}\n"
                      "Mozkey changed mitsume-ggml/cpp/CMakeLists.txt to use a pinned local copy.\n"
                      "See kleidiai-Apache-2.0.txt and kleidiai-BSD-3-Clause.txt.\n"
                      + arm_notices(arm / "kai"))
        for file in sorted(arm.glob("NOTICE*")):
            if file.is_file():
                blocks.append(file.read_text(encoding="utf-8"))
    blocks.append("Rust registry sources (including build dependencies). "
                  "This inventory does not imply all code is linked.")
    home = Path(os.environ.get("CARGO_HOME") or Path.home() / ".cargo")
    rows = packages((src / "Cargo.lock").read_bytes())
    for row in rows:
        blocks.extend(crate_notices(home / "registry/cache", *row))
    print(f"MITSUME_CRATE_NOTICES={len(rows)}", flush=True)
    return ("\n\n".join(blocks) + "\n").encode("utf-8")
