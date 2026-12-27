# Third-party notices

This project includes third-party software, model files, and generated
dictionary data.

## Bundled runtime and model notices

Platform-specific notices for bundled nagamochi runtime and model files are maintained at:

- Windows: `src/win32/installer/zenz_runtime/licenses/THIRD_PARTY_NOTICES.md`
- macOS: `src/mac/installer/zenz_runtime/licenses/THIRD_PARTY_NOTICES.md`

The nagamochi v1 Stage 2 GGUF contains model weights under Apache 2.0 and a
tokenizer from the Kyoto University NLP group under CC BY-SA 4.0.
The platform notices include the tokenizer attribution and license links,
the llama.cpp / ggml runtime terms and the local inference privacy note.
The existing Zenz GGUF and its original notice remain in the source checkout
for legacy builds. The Windows and macOS nagamochi packages exclude them.

### Mitsume development builds

Development packages can include the CPU scoring worker and Nano. Medium is optional.
Look under `mitsume/licenses/` on Windows or
`Mozc.app/Contents/Resources/MitsumeRuntime/licenses/` on macOS.

- [mitsume-engine](https://github.com/sizumita/mitsume-engine/tree/0aa24b877a9fb38aed7cc577715f8633f8ad75d5)
  (Apache-2.0, sizumita). Mozkey adds direct character LM scoring to
  `mitsume-ggml/src/lib.rs` and supplies the worker. The license is in
  `mitsume-LICENSE.txt` on Windows and `mitsume-engine-LICENSE.txt` on macOS.
- [Mitsume v1 Nano](https://huggingface.co/sizumita/mitsume-v1-nano/tree/5a215cb9b37b307a8c61a879e15b4e9a82296b9a)
  (Apache-2.0, sizumita). The adjacent `nano/` directory contains the original
  weights, configuration, vocabulary, LICENSE and README.md. The conversion
  dictionaries `lexicon.dict` and `english.dat` are excluded.
- [Mitsume v1 Medium](https://huggingface.co/sizumita/mitsume-v1-medium/tree/45bda2ec1a10bc71b407940744a03b692f7b5fe8)
  (Apache-2.0, sizumita). The `medium/` directory retains the original
  configuration, vocabulary, LICENSE and README.md. For direct Q8 builds on
  Windows and macOS, Mozkey contributors omit 141 Pruner tensors and convert
  96 matrices to signed block-64 INT8 with F16 maxima
  (`mozkey-direct-q8-b64-v1`). The other 102 tensors retain their original
  F16 values. Mozkey adds loaders to
  `mitsume-ggml/cpp/direct_charlm_sme2.hpp` and `mitsume-ggml/cpp/ggml_charlm.cpp`
  in a private build copy. The original-weight build quantizes at load time.
- [ggml](https://github.com/ggml-org/ggml/tree/4b326040f9303c302abf1ab9703261be2286b167)
  (MIT, the ggml authors). See `ggml-LICENSE.txt`.
- For Windows ARM64 and Intel macOS, Mozkey adapts the engine's CMake and
  Cargo build scripts in a temporary copy to build the CPU backend for the
  target. For both Mac architectures, Mozkey adjusts the engine headers and
  ggml CMake files in that copy to use the macOS 12 Accelerate ABI.
- For Apple silicon, including the arm64 slice of Universal builds, Mozkey
  sets a shared Arm CPU baseline in the engine's CMake files and selects a local
  [KleidiAI](https://github.com/ARM-software/kleidiai/tree/c80157210987eedaab2509638ef5e15950c53a8c)
  checkout. See `kleidiai-Apache-2.0.txt`, `kleidiai-BSD-3-Clause.txt` and
  the source attributions in `Mitsume-notices.txt`.

[The notice generator](tools/mitsume/notices.py) includes the Mozkey BSD terms,
modification notes and license files from the locked Rust registry archives
in `Mitsume-notices.txt`. Its inventory includes build dependencies.

## Qt Base

Mozkey uses Qt Base under LGPLv3. Both LGPLv3 and GPLv3 license texts
are included in [credits_en.html](src/data/installer/credits_en.html).
This does not change the license of Mozkey's own code.

The current default Qt source input is pinned in
[`update_deps.py`](src/build_tools/update_deps.py). The build recipe is
[`build_qt.py`](src/build_tools/build_qt.py), which applies a local
`qyieldcpu.h` compatibility modification after extracting the archive.
An unmodified upstream archive alone is therefore not the complete
corresponding source for builds using that recipe.

For each distributed binary, verify the actual Qt source revision, local
changes, configuration and build/install scripts. Provide the complete
corresponding source for the distributed Qt libraries (including changes
and the applicable build/install scripts) through an appropriate GPLv3
section 6 source-delivery method, and identify it alongside the binary.
Verify that users can use an interface-compatible modified Qt library or
otherwise exercise their LGPLv3 relinking rights, including any required
installation information. Modification of the Qt portions and reverse
engineering for debugging such modifications are not restricted by Mozkey.
Review the applicable Qt third-party notices as well.

This description is not evidence that a particular release has satisfied
these obligations; the exact release inputs and source delivery must be
verified before distribution.

## Generated dictionary data

Release-bundled dictionary notices, source revisions and upstream legal
attributions are maintained in
[DICTIONARY_NOTICES.md](src/data/installer/DICTIONARY_NOTICES.md).
The bundled notice also includes `SudachiDict-LEGAL.txt`.

This project can build a `daily` dictionary profile from generated dictionary
data derived from third-party sources.

Generated dictionary artifacts are not committed to this repository by default.
Before redistributing a built package that includes generated dictionaries,
check the upstream source licenses, attribution requirements, and distribution
notes.

### Mozc

* Source: [https://github.com/google/mozc](https://github.com/google/mozc)
* Used for: base dictionary, id.def, dictionary build system
* License note: Mozc code is BSD-3-Clause. Dictionary data under
  `src/data/dictionary_oss/` is mixed; see
  `src/data/dictionary_oss/README.txt` in the upstream Mozc source tree.

### merge-ut-dictionaries

* Source: [https://github.com/utuhiro78/merge-ut-dictionaries](https://github.com/utuhiro78/merge-ut-dictionaries)
* Used for: merge-ut daily dictionary profile
* License note: the pinned upstream README describes the generated
  `mozcdic-ut.txt` as `Mixed`, while its LICENSE file says `Combined`.
  These descriptions are not a single license grant for all entries.
* Data/license note: upstream lists source-specific license notes including
  Japanese Wikipedia-derived data, Mozc dictionary data, id.def, and source code.

### dic-nico-intersection-pixiv (standalone only)

* Default source: [Niccori250k fork](https://github.com/Niccori250k/dic-nico-intersection-pixiv),
  at the pinned revision recorded in `tools/dictionary/locks/optional_nico_pixiv.json`.
* Original project: [ncaq/dic-nico-intersection-pixiv](https://github.com/ncaq/dic-nico-intersection-pixiv).
* Used for: nico/pixiv delta dictionary
* Provenance: the importer verifies the pinned revision, file size, and SHA-256,
  and records the source details in a generated manifest.
* License / generated output: both project READMEs state that the source code is
  MIT-licensed and that the authors do not claim copyright over the generated
  dictionary output. This is not a license grant on behalf of the
  original encyclopedia or data owners. This source is excluded from daily
  dictionaries and release packages.

### mozcdic-ut-personal-names

* Source: [https://github.com/utuhiro78/mozcdic-ut-personal-names](https://github.com/utuhiro78/mozcdic-ut-personal-names)
* Used for: personal names dictionary
* License: Apache License, Version 2.0

### Mozkey syntax guard dictionary

* Source: this repository
* Used for: small grammar-boundary guard dictionary
* Generated by: `tools/dictionary/generate_syntax_guard_dictionary.py`
