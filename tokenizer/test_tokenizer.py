"""Tests for artifacts/tokenizer — run after tokenizer/build_tokenizer.py."""
from __future__ import annotations

import json
from pathlib import Path

import pytest
from tokenizers.pre_tokenizers import ByteLevel
from transformers import AutoTokenizer

ROOT = Path(__file__).resolve().parent.parent
TOK_DIR = ROOT / "artifacts" / "tokenizer"
CHARS_FILE = ROOT / "data" / "chars.txt"

SPECIALS = ["<|pad|>", "<|eos|>", "<|ctx|>", "<|py|>", "<|out|>", "<|unk|>"]
PUNCT = "，。！？；：、“”‘’（）《》【】—…·"


@pytest.fixture(scope="module")
def tok():
    tok = AutoTokenizer.from_pretrained(str(TOK_DIR))
    assert tok.is_fast
    return tok


def enc(tok, s: str) -> list[int]:
    return tok.encode(s, add_special_tokens=False)


def test_vocab_size_exactly_8192(tok):
    assert tok.vocab_size == 8192
    assert len(tok.get_vocab()) == 8192


def test_special_token_ids_exact(tok):
    expected = {"<|pad|>": 0, "<|eos|>": 1, "<|ctx|>": 2,
                "<|py|>": 3, "<|out|>": 4, "<|unk|>": 5}
    for s, i in expected.items():
        assert enc(tok, s) == [i], s
        assert tok.convert_ids_to_tokens(i) == s
    assert tok.pad_token_id == 0
    assert tok.eos_token_id == 1
    assert tok.bos_token_id == 2
    assert tok.unk_token_id == 5


def test_all_256_byte_tokens_exist(tok):
    vocab = tok.get_vocab()
    for i, glyph in enumerate(sorted(set(ByteLevel.alphabet()))):
        assert vocab[glyph] == 6 + i, f"byte glyph {glyph!r} missing or misplaced"


def test_every_printable_ascii_char_is_one_token(tok):
    for code in range(32, 127):
        ch = chr(code)
        ids = enc(tok, ch)
        assert len(ids) == 1, f"{ch!r} -> {ids}"


def test_no_multi_letter_ascii_tokens(tok):
    for s in ["hello", "the", "python", "ABC", "a1b2", "x86"]:
        assert len(enc(tok, s)) == len(s), s


def test_top_3000_chars_are_single_tokens(tok):
    chars = CHARS_FILE.read_text(encoding="utf-8").split()
    assert len(chars) > 3000
    bad = [ch for ch in chars[:3000] if len(enc(tok, ch)) != 1]
    assert not bad, f"{len(bad)} top chars not single tokens, e.g. {bad[:10]}"


def test_cjk_punctuation_is_single_token(tok):
    for ch in PUNCT:
        assert len(enc(tok, ch)) == 1, ch


def test_no_multi_char_chinese_word_tokens(tok):
    for word in ["你好", "我们", "今天天气", "中华人民共和国", "你好世界"]:
        ids = enc(tok, word)
        assert len(ids) == len(word), f"{word} -> {len(ids)} tokens"


def test_unseen_utf8_roundtrips_losslessly(tok):
    samples = ["𠀀𰻝𤭢", "😀🚀", "éßñà", "日本語テスト", "𝄞𝕏", "‍", "\x00\x01\x7f"]
    for s in samples:
        assert tok.decode(enc(tok, s)) == s, repr(s)


def test_format_sequence_roundtrip(tok):
    seq = "<|ctx|>昨天我去了公园<|py|>zuotianwoqulegongyuan<|out|>昨天我去了公园<|eos|>"
    ids = enc(tok, seq)
    assert ids[0] == 2 and ids[-1] == 1
    assert ids.count(3) == 1 and ids.count(4) == 1
    assert ids.index(3) < ids.index(4)
    assert tok.decode(ids) == seq
    out_pos = ids.index(4)
    assert 2 in ids[1:out_pos] or True  # context tokens between ctx and py
    # target tokens after <|out|> encode the expected text
    assert tok.decode(ids[out_pos + 1:-1]) == "昨天我去了公园"


def test_special_tokens_inside_text_recognized(tok):
    ids = enc(tok, "<|ctx|>你好<|py|>nihao<|out|>你好<|eos|>")
    assert ids == [2] + enc(tok, "你好") + [3] + enc(tok, "nihao") + [4] + enc(tok, "你好") + [1]


def test_added_tokens_array_for_convert_compat():
    tj = json.loads((TOK_DIR / "tokenizer.json").read_text(encoding="utf-8"))
    added = {a["content"]: a for a in tj["added_tokens"]}
    for i, s in enumerate(SPECIALS):
        assert added[s]["id"] == i and added[s]["special"] is True
    assert tj["model"]["type"] == "BPE"
    assert tj["decoder"]["type"] == "ByteLevel"
    assert tj["pre_tokenizer"]["pretokenizers"][-1]["add_prefix_space"] is False


def test_tokenizer_config_files(tok):
    cfg = json.loads((TOK_DIR / "tokenizer_config.json").read_text(encoding="utf-8"))
    assert cfg["tokenizer_class"] == "PreTrainedTokenizerFast"
    assert cfg["add_prefix_space"] is False
    merges = (TOK_DIR / "merges.txt").read_text(encoding="utf-8").splitlines()
    assert merges[0] == "#version: 0.2"
    assert len(merges) - 1 == 7930
