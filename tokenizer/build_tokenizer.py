#!/usr/bin/env python3
"""Build the ObjectForest ByteLevel BPE tokenizer (vocab_size == 8192).

Run: .venv/bin/python data/download_rime_ice.py   (first, for data/chars.txt)
     .venv/bin/python tokenizer/build_tokenizer.py

Design:
- Special tokens occupy IDs 0..5: <|pad|> <|eos|> <|ctx|> <|py|> <|out|> <|unk|>.
- The 256 ByteLevel base byte tokens occupy IDs 6..261 (clean UTF-8 fallback).
- The remaining ~7930 merge tokens are constructed manually: each selected
  character gets only INTRA-character byte merges (its 2-byte UTF-8 prefix plus
  its final byte). No multi-character Chinese word tokens, no multi-letter
  ASCII tokens exist, so every printable ASCII char and every selected Chinese
  char tokenizes as exactly 1 token. Selecting chars greedily by frequency
  until the merge budget is exhausted makes the tokenizer fully deterministic.
- The tokenizer.json layout (BPE model, ByteLevel decoder, added_tokens array
  mirroring the specials like GPT-2's <|endoftext|>) is what llama.cpp's
  convert_hf_to_gguf.py parses via AutoTokenizer.from_pretrained.
"""
from __future__ import annotations

import json
import re
import sys
from pathlib import Path

from tokenizers import AddedToken, Tokenizer, decoders, models, pre_tokenizers

ROOT = Path(__file__).resolve().parent.parent
CHARS_FILE = ROOT / "data" / "chars.txt"
OUT_DIR = ROOT / "artifacts" / "tokenizer"

VOCAB_SIZE = 8192
MAX_SINGLE_TOKEN_CHARS = VOCAB_SIZE - 256 - 6  # 7930 merges available
SPECIALS = ["<|pad|>", "<|eos|>", "<|ctx|>", "<|py|>", "<|out|>", "<|unk|>"]
PUNCT = "，。！？；：、“”‘’（）《》【】—…·"


def bytes_to_unicode() -> dict[int, str]:
    """Canonical GPT-2 byte -> glyph map (same as the tokenizers lib)."""
    bs = (list(range(ord("!"), ord("~") + 1))
          + list(range(ord("¡"), ord("¬") + 1))
          + list(range(ord("®"), ord("ÿ") + 1)))
    cs = bs[:]
    n = 0
    for b in range(256):
        if b not in bs:
            bs.append(b)
            cs.append(256 + n)
            n += 1
    return dict(zip(bs, [chr(c) for c in cs]))


def load_priority_chars() -> list[str]:
    if not CHARS_FILE.is_file():
        sys.exit(f"{CHARS_FILE} missing; run data/download_rime_ice.py first")
    chars = CHARS_FILE.read_text(encoding="utf-8").split()
    # punctuation must be single tokens regardless of lexicon frequency
    priority = [c for c in PUNCT if c not in chars] + chars
    return priority


def build_merges_and_vocab(priority: list[str]):
    """Emit merges (list of (g0, g1) glyph pairs) and extra vocab entries."""
    glyph_of_byte = bytes_to_unicode()
    merges: list[tuple[str, str]] = []
    vocab_add: dict[str, int] = {}
    prefixes: set[tuple[str, str]] = set()
    budget = MAX_SINGLE_TOKEN_CHARS
    n_chars = 0
    next_id = 256 + len(SPECIALS)
    for ch in priority:
        b = ch.encode("utf-8")
        if len(b) not in (2, 3):
            continue
        g = tuple(glyph_of_byte[x] for x in b)
        new_prefix = g[:2] not in prefixes
        cost = len(b) - 2 + (1 if new_prefix else 0)
        if budget - cost < 0:
            continue
        budget -= cost
        n_chars += 1
        if new_prefix:
            prefixes.add(g[:2])
            merges.append(g[:2])
            vocab_add[g[0] + g[1]] = next_id
            next_id += 1
        if len(b) == 3:
            merges.append((g[0] + g[1], g[2]))
            vocab_add[g[0] + g[1] + g[2]] = next_id
            next_id += 1
    if budget != 0:
        sys.exit(f"merge budget not exhausted ({budget} left); add more chars to data/chars.txt")
    return merges, vocab_add, n_chars


def main() -> None:
    priority = load_priority_chars()
    merges, vocab_add, n_chars = build_merges_and_vocab(priority)

    glyphs = sorted(bytes_to_unicode().values())
    # ByteLevel.alphabet() returns the same glyph set but in nondeterministic
    # order; ids must not depend on it.
    assert set(pre_tokenizers.ByteLevel.alphabet()) == set(glyphs), "ByteLevel alphabet mismatch"

    vocab = {tok: i for i, tok in enumerate(SPECIALS)}
    for i, glyph in enumerate(glyphs):
        vocab[glyph] = i + len(SPECIALS)
    vocab.update(vocab_add)
    assert len(vocab) == VOCAB_SIZE, f"vocab size {len(vocab)} != {VOCAB_SIZE}"

    tokenizer = Tokenizer(models.BPE(vocab=vocab, merges=merges, unk_token=None))
    specials_regex = "(" + "|".join(re.escape(t) for t in SPECIALS) + ")"
    tokenizer.pre_tokenizer = pre_tokenizers.Sequence([
        pre_tokenizers.Split(specials_regex, behavior="isolated"),
        pre_tokenizers.ByteLevel(add_prefix_space=False, use_regex=False),
    ])
    tokenizer.decoder = decoders.ByteLevel()

    OUT_DIR.mkdir(parents=True, exist_ok=True)
    tokenizer.save(str(OUT_DIR / "tokenizer.json"))

    # Mirror the specials in added_tokens (GPT-2 layout) so transformers marks
    # them special and convert_hf_to_gguf.py's SpecialVocab finds their IDs.
    with open(OUT_DIR / "tokenizer.json", encoding="utf-8") as f:
        tj = json.load(f)
    tj["added_tokens"] = [
        {"id": i, "content": tok, "single_word": False, "lstrip": False,
         "rstrip": False, "normalized": True, "special": True}
        for i, tok in enumerate(SPECIALS)
    ]
    with open(OUT_DIR / "tokenizer.json", "w", encoding="utf-8") as f:
        json.dump(tj, f, ensure_ascii=False, indent=2)

    with open(OUT_DIR / "vocab.json", "w", encoding="utf-8") as f:
        json.dump(vocab, f, ensure_ascii=False)
    with open(OUT_DIR / "merges.txt", "w", encoding="utf-8") as f:
        f.write("#version: 0.2\n")
        for g0, g1 in merges:
            f.write(f"{g0} {g1}\n")

    config = {
        "add_prefix_space": False,
        "bos_token": "<|ctx|>",
        "eos_token": "<|eos|>",
        "pad_token": "<|pad|>",
        "unk_token": "<|unk|>",
        "additional_special_tokens": ["<|py|>", "<|out|>"],
        "clean_up_tokenization_spaces": False,
        "model_max_length": 256,
        "tokenizer_class": "PreTrainedTokenizerFast",
    }
    with open(OUT_DIR / "tokenizer_config.json", "w", encoding="utf-8") as f:
        json.dump(config, f, ensure_ascii=False, indent=2)
    with open(OUT_DIR / "special_tokens_map.json", "w", encoding="utf-8") as f:
        json.dump({k: v for k, v in config.items()
                   if k in ("bos_token", "eos_token", "pad_token", "unk_token",
                            "additional_special_tokens")}, f, ensure_ascii=False, indent=2)

    print(f"vocab_size: {len(vocab)} (specials 0-5, bytes 6-261, merges {len(merges)})")
    print(f"single-token chars: {n_chars} (+{len(PUNCT)} punctuation)")
    print(f"saved to {OUT_DIR}/")


if __name__ == "__main__":
    main()
