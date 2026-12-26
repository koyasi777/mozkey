# Third-party notices

This product includes third-party software and model files.

## nagamochi v1 Stage 2 GGUF

- Repository: Miwa-Keita/nagamochi-v1-stage2-gguf
- Revision: f8c94fb3efe4915b21dddf8bdeafd3a27682d8d4
- Original model file: model-Q5_K_M.gguf
- Included file: models/nagamochi-v1-stage2-Q5_K_M.gguf
- Weights by Miwa-Keita: Apache License 2.0
- Embedded tokenizer derived from Kyoto University NLP group (ku-nlp), Japanese character-level GPT-2 Small: CC BY-SA 4.0
- Source: https://huggingface.co/Miwa-Keita/nagamochi-v1-stage2-gguf/tree/f8c94fb3efe4915b21dddf8bdeafd3a27682d8d4
- Attribution, license links and packaging changes: nagamochi-v1-stage2-gguf.txt

## llama.cpp / ggml runtime

- Project: ggml-org/llama.cpp
- Source repository URL: https://github.com/ggml-org/llama.cpp
- Source tag: v0.7.0
- Source commit: 620d2225cc436ab0b001e3200e590e3b286ef9ab
- Mozkey tokenizer compatibility patch SHA256: 6DB5C11B2DA8415D6B37200EC6AA4F3FDCDDE8EFB1E7A71375FE331A7B0E829A
- Patched src/llama-vocab.cpp SHA256: 2CEF3BDD758D9F2EB4CB80C1FC149C75461E9E32AF06E03D67D99E36FF69BBED
- Source assets:
  - x64/llama-server.exe
  - arm64/llama-server.exe
- Installed file name: llama-server.exe
- Runtime policy: CPU-only; ggml/llama are statically linked into llama-server.exe. Windows x64 is an isolated MSVC Release build with the tracked tokenizer and dual-liveness patches (SHA256 35B953C97F870CBD7426DC865783BE36090F841C273AE779BD098E9F080F3735). Windows ARM64 is a ClangCL build with the tokenizer patch, GGML_NATIVE=OFF, GGML_CPU_ARM_ARCH=armv8-a (SHA256 6BDE0FAF466261C8233298ECB2BDF01A78AAEBE9729C03BA4EA95F045F772737). Source is pinned to upstream v0.7.0; MSI installed-lifecycle validation remains pending.
- Microsoft Visual C++ runtime DLLs remain external dependencies and are supplied by the architecture-specific MSI runtime payload.
- License: MIT License

## Privacy note

Nagamochi conversion runs on the local machine. The scorer uses the
bundled llama-server on 127.0.0.1. Model staging is a build step.
