# ObjectForest — Authoritative Technical Specification

## 1. Goal & Scope
**ObjectForest** is an open-source, 100% offline, privacy-first native Linux Chinese Pinyin Input Method Editor (IME) powered by a small language model trained **from scratch** with HuggingFace `Qwen3ForCausalLM` architecture (`Qwen3Config`).

- **Target Language**: Simplified Chinese (简体中文)
- **Input Modes**: Quanpin (全拼), Jianpin (简拼), Mixed Quanpin+Jianpin, apostrophe/space separated pinyin, inline ASCII/English passthrough, QWERTY typo tolerance
- **Platform**: Fedora Linux (GNOME Wayland, native IBus Engine)
- **Core Split**: Decoupled C++ inference daemon (`engine/build/objectforest-daemon`) + pure Python/GI IBus frontend (`frontend/ibus/main.py`)

## 2. Model & Task Format (Route B: End-to-End Phonetic-to-Text)

### 2.1 Sequence Format
```
<|ctx|>{left_context}<|py|>{pinyin_input}<|out|>{target_text}<|eos|>
```

### 2.2 Fixed Special Token IDs
| ID | Token | Meaning |
|----|-------|---------|
| `0` | `<\|pad\|>` | Padding token |
| `1` | `<\|eos\|>` | End of sequence / candidate terminator |
| `2` | `<\|ctx\|>` | Left context marker |
| `3` | `<\|py\|>` | Pinyin input marker |
| `4` | `<\|out\|>` | Target Chinese text output marker |
| `5` | `<\|unk\|>` | Unknown fallback marker |

### 2.3 Training Loss Masking
Compute cross-entropy loss **ONLY** on tokens strictly after `<|out|>` up to and including `<|eos|>`. All labels up to and including `<|out|>` (and `<|pad|>`) must be set to `-100`.

### 2.4 Model Architecture (`train/model_config.py`)
Use HuggingFace `Qwen3ForCausalLM` (`Qwen3Config`). Fallback to `Qwen2ForCausalLM` only if `llama.cpp`'s `convert_hf_to_gguf.py` hits an unresolvable incompatibility.

Common config:
- `vocab_size`: `8192`
- `tie_word_embeddings`: `True`
- `max_position_embeddings`: `256`
- `rms_norm_eps`: `1e-6`
- `rope_theta`: `10000.0`
- `head_dim`: `64`
- `pad_token_id`: `0`, `bos_token_id`: `2`, `eos_token_id`: `1`

Presets:
- **`tiny`** (~15.7M params, fast local smoke test & ultra-low latency):
  - `hidden_size=384`, `intermediate_size=1024`, `num_hidden_layers=8`, `num_attention_heads=6`, `num_key_value_heads=2`, `head_dim=64`
- **`base`** (~32.4M params, default for cloud GPU full training):
  - `hidden_size=512`, `intermediate_size=1408`, `num_hidden_layers=10`, `num_attention_heads=8`, `num_key_value_heads=2`, `head_dim=64`

## 3. Tokenizer Specification (`vocab_size = 8192`)
Must be 100% compatible with `llama.cpp`'s `convert_hf_to_gguf.py` without custom C++ tokenizer hacks.

- **Type**: Standard HuggingFace `ByteLevel` BPE (`PreTrainedTokenizerFast` / `Qwen2TokenizerFast` compatible), `add_prefix_space=False`.
- **Single-character isolation**:
  1. Special tokens occupy IDs `0..5`.
  2. All 256 byte-level base tokens exist so arbitrary UTF-8 falls back cleanly without dropping characters.
  3. Every printable ASCII character (`a-z`, `A-Z`, `0-9`, punctuation, space) is **exactly 1 token** (guarantees 100% exact KV-cache prefix reuse on every keystroke and character-level typo tolerance).
  4. Top ~7,900 Simplified Chinese single characters + common CJK punctuation (`，。！？；：、“”‘’（）《》【】—…·`) are each **exactly 1 token**, constructed via valid intra-character ByteLevel BPE merges.
  5. Do NOT create multi-character Chinese word tokens or multi-letter ASCII tokens; keep the tokenizer strictly single-character for exact pinyin keystroke alignment.
  6. Total vocab size must equal exactly `8192`.
- Save to `artifacts/tokenizer/` (with `tokenizer.json`, `tokenizer_config.json`, `vocab.json`, `merges.txt`).

## 4. Data Synthesis & Shards
- `data/download_rime_ice.py`: Parses `third_party/rime-ice` YAML dicts into `data/lexicon.tsv` with tab-separated columns:
  ```
  pinyin\tword\tfreq
  ```
  where `pinyin` is lowercase space-free Quanpin (with `ü -> v`), Simplified Chinese words only, deduplicated by keeping highest frequency per `(pinyin, word)`. Also emits `data/chars.txt` (ordered Simplified Chinese characters + frequencies) for tokenizer construction if helpful.
- `data/synthesize.py`: Given Chinese text sentences/phrases, slices commit spans (2–16 chars) with 0–64 chars of preceding `left_context`, converts via `pypinyin` (`Style.NORMAL`, `v_to_u=False` -> normalize `ü` to `v`), and samples input styles:
  - 45% unspaced Quanpin (`jintiantianqizhenhao`)
  - 20% mixed Quanpin+Jianpin (`jintian tq zh` / `jttianqi`)
  - 15% pure Jianpin (`jttqzh`)
  - 10% apostrophe/space separated (`xi'an`, `jin tian`)
  - 10% QWERTY typo-injected Quanpin (adjacent key swap, adjacent key substitution, or single dropped vowel)
  - Preserve inline ASCII words/digits intact.
- `data/prepare_dataset.py`:
  - `--mode smoke`: Builds ~50k–100k local samples from `rime-ice` phrases + realistic Simplified Chinese sentence templates/corpora into `data/processed_smoke/` (`train.bin`, `val.bin` as `uint16` flat arrays, or `train_ids.bin` + `train_offsets.bin` + `train_out_pos.bin` + `meta.json` — keep the shard format dead simple and document exact binary layout in `meta.json`!).
  - `--mode full`: Streams open Simplified Chinese corpora from HuggingFace/ModelScope (supports `HF_ENDPOINT=https://hf-mirror.com`) for cloud GPU training into `data/processed_full/`.
- `bench/eval_cases.jsonl`: At least 100 diverse Simplified Chinese test cases with fields `{"id", "category", "context", "pinyin", "expected"}` covering `quanpin`, `jianpin`, `mixed`, `context_disambiguation`, `typo`, `english_mix`.

## 5. Cloud Training Package (`train/cloud/`)
- `train/cloud/setup_cloud.sh`: Installs Python deps on AutoDL / Linux RTX 4090 server with `HF_ENDPOINT=https://hf-mirror.com` support.
- `train/cloud/train_cloud.sh`: Launches `torchrun` DDP training in `bf16` with cosine LR schedule, gradient accumulation, checkpoint resume, and runs `train/export_gguf.py` on completion.

## 6. C++ Inference Daemon (`engine/`)
- Executable: `engine/build/objectforest-daemon` (C++17, links `third_party/llama.cpp/build` `llama`/`ggml` + `sqlite3` + `pthread`).
- Socket: `$XDG_RUNTIME_DIR/objectforest.sock` (fallback `/tmp/objectforest-$UID.sock`).
- Line-delimited JSON protocol:
  - Request `{"op":"ping"}` -> Response `{"ok":true,"model_loaded":true,"lexicon_entries":<int>}`
  - Request `{"op":"query","req_id":<int>,"context":"...","pinyin":"...","top_k":5}` -> Response `{"req_id":<int>,"candidates":[{"text":"...","score":<float>,"source":"user|neural|lexicon"}],"latency_ms":<float>}`
  - Request `{"op":"commit","pinyin":"...","text":"..."}` -> Response `{"ok":true}` (persists to `~/.local/share/objectforest/user_dict.db` with timestamp & hit count)
  - Request `{"op":"reset"}` -> Response `{"ok":true}` (clears active KV cache state)
- **Inference design**:
  1. **KV-Cache Prefix Reuse**: Cache token sequence of `<|ctx|>{context}<|py|>{pinyin}`; on incremental keystroke compute LCP `lcp`, remove tail via the current `llama.cpp` memory/KV API (`llama_memory_seq_rm` etc. — inspect `third_party/llama.cpp/include/llama.h`), decode only delta tokens + `<|out|>`.
  2. **Compact Beam Search**: `beam_size=4`, `max_new_tokens=32`, terminates on `<|eos|>`.
  3. **Hybrid Candidate Fusion**: Merge (a) SQLite user dictionary matches with recency decay boost, (b) neural Beam candidates, and (c) fast in-memory Trie matches from `data/lexicon.tsv` (supporting both Quanpin and Jianpin initials).
- Performance target on AMD Ryzen 7 5800H: P95 single-keystroke latency `< 25ms` (ideal `< 15ms`).

## 7. Native Linux IBus Frontend (`frontend/ibus/`)
- `frontend/ibus/main.py` (`#!/usr/bin/env python3`, **pure stdlib + `gi.repository.IBus`/`GLib` only**, NO pip deps).
- Auto-starts `objectforest-daemon` if socket is missing/unreachable.
- Handles `a-z` + `'` preedit, `Space` / `1-5` commit, `Enter` raw ASCII commit, `Backspace` edit, `-`/`=`/`PageUp`/`PageDown` pagination, `Shift` tap Chinese/English toggle, Chinese punctuation conversion, and rolling 64-char `left_context` buffer (reset on focus-out / cursor navigation keys).
- `frontend/ibus/objectforest.xml.in` & `frontend/ibus/install.sh` (installs component XML to `/usr/share/ibus/component/objectforest.xml` and runs `ibus write-cache`).
