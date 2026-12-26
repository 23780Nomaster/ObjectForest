"""Tests for train/export_gguf.py pure helpers (SPEC.md task 2b)."""
from __future__ import annotations

import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT))

import export_gguf  # noqa: E402


def test_parse_llama_ids():
    assert export_gguf.parse_llama_ids("[2, 1047, 399]\n") == [2, 1047, 399]
    assert export_gguf.parse_llama_ids("[]\n") == []


def test_required_parity_strings_present():
    required = [
        "<|ctx|>今天天气<|py|>zhenhao<|out|>真好<|eos|>",
        "<|ctx|>我想去<|py|>xi'an<|out|>西安<|eos|>",
        "<|ctx|><|py|>jttq<|out|>今天天气<|eos|>",
        "<|ctx|>用Python<|py|>xieyige<|out|>写一个<|eos|>",
        "<|ctx|>Hello world!<|py|>nihao<|out|>你好！<|eos|>",
    ]
    assert all(s in export_gguf.PARITY_STRINGS for s in required)
