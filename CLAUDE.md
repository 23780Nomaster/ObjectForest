# ObjectForest — Claude Code Instructions

Read `docs/SPEC.md` before writing code. It is the authoritative technical specification for this repository.

## Environment Rules (CRITICAL)
- **Python 3.12 venv** (`.venv/bin/python`, `.venv/bin/pytest`): Use for `tokenizer/`, `data/`, `train/`, `bench/`. Do NOT use system Python 3.15 for ML packages.
- **System Python 3.15** (`/usr/bin/python3`): Use ONLY for `frontend/ibus/` (`main.py`, `test_ibus_logic.py`) because Fedora's `python3-gobject` (`gi.repository.IBus`) is installed there. Keep `frontend/ibus/main.py` pure stdlib + `gi.repository` with zero pip dependencies.
- **C++ build**: `cmake` + `ninja` (or make) + `g++`, C++17. Always inspect `third_party/llama.cpp/include/llama.h` before calling `llama.cpp` APIs (the API evolves frequently).
- **Security**: Never commit or write credentials, passwords, or secrets into any file.

## Repository Layout
```
ObjectForest/
├── docs/SPEC.md          # Authoritative spec
├── third_party/
│   ├── rime-ice/         # Shallow clone of iDvel/rime-ice
│   └── llama.cpp/        # Shallow clone & build of ggerganov/llama.cpp
├── tokenizer/            # Custom 8192-vocab single-char ByteLevel BPE
├── data/                 # rime-ice parser, pinyin synthesis, memmap shard builder
├── train/                # Qwen3ForCausalLM presets, train loop, GGUF export, cloud scripts
├── engine/               # C++17 objectforest-daemon (llama.cpp + Trie + SQLite)
├── frontend/ibus/        # Native Linux IBus engine (system python3 + GI)
├── bench/                # Evaluation cases & end-to-end benchmark runner
└── artifacts/            # Generated tokenizer, checkpoints, GGUF models (gitignored)
```

## Coding Conventions
- Keep modules focused, clean, well-typed, and testable.
- Write unit tests for every module you build and run them before finishing.
- Do not modify files outside the scope of your assigned task.
