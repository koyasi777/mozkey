# Third-party notices

The following notices apply to macOS builds that include the optional AI runtime.

## nagamochi v1 Stage 2 GGUF

- Repository: Miwa-Keita/nagamochi-v1-stage2-gguf
- Revision: f8c94fb3efe4915b21dddf8bdeafd3a27682d8d4
- Original model file: model-Q5_K_M.gguf
- Model path when included: models/nagamochi-v1-stage2-Q5_K_M.gguf
- Weights by Miwa-Keita: Apache License 2.0
- Embedded tokenizer derived from Kyoto University NLP group (ku-nlp), Japanese character-level GPT-2 Small: CC BY-SA 4.0
- Source: https://huggingface.co/Miwa-Keita/nagamochi-v1-stage2-gguf/tree/f8c94fb3efe4915b21dddf8bdeafd3a27682d8d4
- Attribution, license links and packaging changes: nagamochi-v1-stage2-gguf.txt

## llama.cpp / ggml runtime

- Project: ggml-org/llama.cpp
- Source repository URL: https://github.com/ggml-org/llama.cpp
- Source tag: v0.7.0
- Source commit: 620d2225cc436ab0b001e3200e590e3b286ef9ab
- Executable when included: llama-server (macOS Universal, arm64 and x86_64)
- License: MIT License
- Notes: Distributed as local inference runtime components used by the bundled nagamochi GGUF model.

## Privacy note

When included, nagamochi runs on the local machine. The scorer uses the
bundled llama-server on 127.0.0.1. Model staging is a build step.
