"""Tests for data synthesis, typo injection, ASCII preservation, shard layout
and the full-mode streaming path. Run: .venv/bin/pytest data/"""
from __future__ import annotations

import json
import random
import sys
from pathlib import Path

import numpy as np
import pytest

import synthesize
from synthesize import (COMMIT_MAX, CTX_MAX, choose_span, inject_typo,
                        pinyin_for_span, span_syllables, split_segments,
                        style_apostrophe, style_jianpin, style_mixed,
                        style_quanpin, synthesize_sample)
from prepare_dataset import (DEFAULT_DATASETS, FLUSH_SAMPLES, MAX_SEQ_LEN,
                             ShardWriter, build_sample, is_clean_cn,
                             parse_repo_config, split_text_segments)

ROOT = Path(__file__).resolve().parent.parent

PARTS = [["jin", "tian", "tian", "qi", "zhen", "hao"]]
PARTS_XIAN = [["xi", "an"]]


def edit_distance(a: str, b: str) -> int:
    prev = list(range(len(b) + 1))
    for i, ca in enumerate(a, 1):
        cur = [i]
        for j, cb in enumerate(b, 1):
            cur.append(min(prev[j] + 1, cur[j - 1] + 1,
                           prev[j - 1] + (ca != cb)))
        prev = cur
    return prev[-1]


# ---- synthesis styles -------------------------------------------------------

def test_quanpin_unspaced():
    assert style_quanpin(PARTS) == "jintiantianqizhenhao"


def test_jianpin_initials():
    assert style_jianpin(PARTS) == "jttqzh"


def test_mixed_quanpin_jianpin():
    syllables = PARTS[0]
    allowed = set(syllables) | {s[0] for s in syllables}
    seen = set()
    for seed in range(60):
        out = style_mixed(PARTS, random.Random(seed))
        # the output concatenates per-syllable choices (full or initial)
        pos = 0
        while pos < len(out):
            nxt = next((len(t) for t in sorted(allowed, key=len, reverse=True)
                        if out.startswith(t, pos)), None)
            assert nxt is not None, f"unparseable mixed output {out!r} at {pos}"
            pos += nxt
        seen.add(out)
    assert len(seen) > 2
    assert any("jin" in o and "tq" in o or "tt" in o for o in seen)


def test_apostrophe_separated():
    assert style_apostrophe(PARTS) == "jin tian tian qi zhen hao"
    assert style_apostrophe(PARTS_XIAN) == "xi'an"
    assert style_apostrophe([["nv", "er"]]) == "nv'er"
    assert style_apostrophe([["pi", "ao"]]) == "pi'ao"


def test_style_probabilities_via_sampling():
    rng = random.Random(3)
    counts = {s: 0 for s in synthesize.STYLES}
    for _ in range(4000):
        counts[synthesize.choose_style(rng)] += 1
    total = sum(counts.values())
    for style, weight in zip(synthesize.STYLES, synthesize.STYLE_WEIGHTS):
        assert abs(counts[style] / total - weight) < 0.03, style


# ---- typo injection ----------------------------------------------------------

def _typo_ok(clean: str, out: str) -> bool:
    if len(out) == len(clean) - 1:
        return edit_distance(clean, out) == 1  # dropped vowel
    if len(out) != len(clean):
        return False
    mism = [i for i, (a, b) in enumerate(zip(clean, out)) if a != b]
    if len(mism) == 1:
        return True  # adjacent substitution
    return (len(mism) == 2 and mism[1] == mism[0] + 1
            and out[mism[0]] == clean[mism[1]] and out[mism[1]] == clean[mism[0]])


def test_typo_is_one_edit():
    rng = random.Random(11)
    clean = style_quanpin(PARTS)
    for _ in range(300):
        out = inject_typo(clean, PARTS, rng)
        assert _typo_ok(clean, out), (clean, out)


def test_typo_kinds_all_occur():
    rng = random.Random(12)
    clean = style_quanpin(PARTS)
    kinds = set()
    for _ in range(500):
        out = inject_typo(clean, PARTS, rng)
        if len(out) < len(clean):
            kinds.add("drop")
        elif sum(a != b for a, b in zip(out, clean)) == 2:
            kinds.add("swap")
        else:
            kinds.add("sub")
    assert kinds == {"drop", "swap", "sub"}


def test_typo_only_touches_pinyin_letters():
    rng = random.Random(13)
    parts = span_syllables("用python写代码")
    for _ in range(200):
        out = inject_typo(style_quanpin(parts), parts, rng)
        assert "python" in out  # verbatim ASCII segment untouched


def test_typo_letters_stay_qwerty():
    rng = random.Random(14)
    clean = style_quanpin(PARTS)
    for _ in range(100):
        out = inject_typo(clean, PARTS, rng)
        assert set(out) <= set("abcdefghijklmnopqrstuvwxyz"), out


# ---- inline ASCII preservation ----------------------------------------------

def test_ascii_preserved_in_every_style():
    text = "我用python3写代码"
    span = (0, len(text))
    rng = random.Random(5)
    for style in synthesize.STYLES:
        sample = synthesize_sample(text, rng, style=style, span=span)
        assert sample["target"] == text
        assert "python3" in sample["pinyin"], (style, sample["pinyin"])
    assert sample["context"] == ""


def test_ascii_digits_preserved():
    parts = span_syllables("有365天")
    assert style_quanpin(parts) == "you 365 tian"
    assert style_jianpin(parts) == "y 365 t"


# ---- span / context invariants -----------------------------------------------

def test_span_and_context_invariants():
    text = "今天天气很好，我们一起去公园散步，然后回家做饭，晚上再看一会儿书。"
    rng = random.Random(6)
    for _ in range(200):
        s = synthesize_sample(text, rng)
        assert 2 <= len(s["target"]) <= COMMIT_MAX
        assert len(s["context"]) <= CTX_MAX
        assert s["target"] in text
        assert s["pinyin"]


def _ascii_alnum(ch: str) -> bool:
    return ch.isascii() and ch.isalnum()


def test_spans_never_split_ascii_words():
    text = "我们团队用python3和golang写服务端程序，部署在linux服务器上。"
    rng = random.Random(8)
    for _ in range(300):
        start, end = choose_span(text, rng)
        # a span boundary must not fall inside an ASCII alnum run
        if 0 < start < len(text):
            assert not (_ascii_alnum(text[start - 1]) and _ascii_alnum(text[start]))
        if 0 < end < len(text):
            assert not (_ascii_alnum(text[end - 1]) and _ascii_alnum(text[end]))


def test_split_segments():
    assert split_segments("用python3写") == [("用", True), ("python3", False),
                                             ("写", True)]


# ---- sample building + shard layout ------------------------------------------

@pytest.fixture(scope="module")
def tok():
    from transformers import AutoTokenizer
    return AutoTokenizer.from_pretrained(str(ROOT / "artifacts" / "tokenizer"))


def test_build_sample_format(tok):
    ids, out_pos = build_sample("昨天我去了公园", "zuotianwoqulegongyuan",
                                "昨天我去了公园", tok)
    assert ids[0] == 2 and ids[-1] == 1
    assert ids[out_pos] == 4
    assert ids.index(3) < out_pos
    assert len(ids) <= MAX_SEQ_LEN


def test_shard_layout_and_loss_mask(tok, tmp_path):
    samples = []
    rng = random.Random(9)
    for _ in range(40):
        s = synthesize_sample("周末我们一起去公园散步，然后回家做饭吃饭。", rng)
        samples.append(build_sample(s["context"], s["pinyin"], s["target"], tok))

    w = ShardWriter(tmp_path, "train")
    for ids, out_pos in samples:
        w.add(ids, out_pos)
    w.close()

    ids = np.fromfile(tmp_path / "train_ids.bin", dtype=np.uint16)
    offsets = np.fromfile(tmp_path / "train_offsets.bin", dtype=np.uint64)
    out_pos = np.fromfile(tmp_path / "train_out_pos.bin", dtype=np.uint16)

    assert len(offsets) == len(samples) + 1
    assert offsets[0] == 0 and offsets[-1] == len(ids)
    assert np.all(np.diff(offsets) > 0)
    assert len(out_pos) == len(samples)
    assert np.all(ids < 8192)

    for i in range(len(samples)):
        s_ids = ids[offsets[i]:offsets[i + 1]]
        assert s_ids[0] == 2 and s_ids[-1] == 1
        assert s_ids[out_pos[i]] == 4
        assert out_pos[i] < len(s_ids)
        # loss-mask boundary invariant
        labels = s_ids.astype(np.int64).copy()
        labels[:out_pos[i] + 1] = -100
        assert np.all(labels[:out_pos[i] + 1] == -100)
        assert np.all(labels[out_pos[i] + 1:] == s_ids[out_pos[i] + 1:])
        assert np.all(labels[out_pos[i] + 1:] >= 0)


def test_shard_writer_incremental_flush(tok, tmp_path, monkeypatch):
    monkeypatch.setattr("prepare_dataset.FLUSH_SAMPLES", 1)
    monkeypatch.setattr("prepare_dataset.MAX_SEQ_LEN", MAX_SEQ_LEN)
    rng = random.Random(10)
    w = ShardWriter(tmp_path, "val")
    expected = []
    for _ in range(30):
        s = synthesize_sample("他每天都在图书馆学习新的知识。", rng)
        ids, out_pos = build_sample(s["context"], s["pinyin"], s["target"], tok)
        w.add(ids, out_pos)
        expected.append((ids, out_pos))
    w.close()
    ids = np.fromfile(tmp_path / "val_ids.bin", dtype=np.uint16)
    offsets = np.fromfile(tmp_path / "val_offsets.bin", dtype=np.uint64)
    out_pos = np.fromfile(tmp_path / "val_out_pos.bin", dtype=np.uint16)
    assert len(offsets) == 31
    for i, (e_ids, e_pos) in enumerate(expected):
        assert list(ids[offsets[i]:offsets[i + 1]]) == e_ids
        assert out_pos[i] == e_pos


def test_smoke_end_to_end_wiring(tok, tmp_path):
    """Small run of the real smoke pipeline into a temp dir."""
    from prepare_dataset import run_smoke
    run_smoke(tmp_path, num_samples=120, seed=1)
    meta = json.loads((tmp_path / "meta.json").read_text(encoding="utf-8"))
    assert meta["train"]["samples"] + meta["val"]["samples"] >= 120
    assert meta["vocab_size"] == 8192
    assert meta["max_seq_len"] == MAX_SEQ_LEN
    for split in ("train", "val"):
        ids = np.fromfile(tmp_path / f"{split}_ids.bin", dtype=np.uint16)
        offsets = np.fromfile(tmp_path / f"{split}_offsets.bin", dtype=np.uint64)
        out_pos = np.fromfile(tmp_path / f"{split}_out_pos.bin", dtype=np.uint16)
        assert offsets[-1] == len(ids)
        assert len(out_pos) == len(offsets) - 1
        assert np.all(np.diff(offsets) >= 2)


# ---- full-mode streaming path -------------------------------------------------

def test_is_clean_cn_filter():
    from download_rime_ice import load_t2s_map
    t2s = load_t2s_map()
    assert is_clean_cn("今天天气很好，我们一起去公园散步吧。", t2s)
    assert not is_clean_cn("你好", t2s)
    assert not is_clean_cn("hello world this is an english sentence", t2s)
    assert not is_clean_cn("這是一個繁體中文的測試句子", t2s)


def test_stream_texts_uses_streaming(monkeypatch):
    import datasets

    class FakeStream:
        def __iter__(self):
            yield from [
                {"text": "今天天气很好我们一起去公园散步吧。"},
                {"text": ""},
                {"text": None},
                {"text": "明天要去公司开会讨论项目进展。"},
            ]

    calls = []
    def fake_load(name, split=None, streaming=None):
        calls.append((name, split, streaming))
        return FakeStream()

    monkeypatch.setattr(datasets, "load_dataset", fake_load)
    from prepare_dataset import stream_texts
    texts = list(stream_texts(["a/b", "c/d"]))
    expected = ["今天天气很好我们一起去公园散步吧。",
                "明天要去公司开会讨论项目进展。"]
    assert texts == expected + expected  # both fake datasets yield the same rows
    assert calls == [("a/b", "train", True), ("c/d", "train", True)]


def test_parse_repo_config():
    assert parse_repo_config("BelleGroup/train_2M_CN") == \
        ("BelleGroup/train_2M_CN", None)
    assert parse_repo_config("opencsg/chinese-fineweb-edu:default") == \
        ("opencsg/chinese-fineweb-edu", "default")
    assert parse_repo_config("repo:cfg:extra") == ("repo", "cfg:extra")


def test_stream_texts_multi_field_extraction(monkeypatch):
    import datasets

    class FakeStream:
        def __iter__(self):
            yield from [
                {"instruction": "请帮我写一首关于春天的诗", "input": "",
                 "output": "春眠不觉晓，处处闻啼鸟。"},
                {"instruction": "太短", "input": None, "output": 123},
            ]

    calls = []

    def fake_load(path, split=None, streaming=None, **kwargs):
        calls.append((path, split, streaming, kwargs))
        return FakeStream()

    monkeypatch.setattr(datasets, "load_dataset", fake_load)
    from prepare_dataset import stream_texts
    texts = list(stream_texts(["BelleGroup/train_2M_CN:default"]))
    assert texts == ["春眠不觉晓，处处闻啼鸟。", "请帮我写一首关于春天的诗"]
    assert calls == [("BelleGroup/train_2M_CN", "train", True,
                      {"name": "default"})]


def test_split_text_segments_punctuation_and_length():
    doc = ("今天天气很好我们一起去公园散步。明天可能会下雨吗？"
           "这一句太短\n我们周末一起去图书馆学习吧！")
    segs = list(split_text_segments(doc))
    assert segs == ["今天天气很好我们一起去公园散步。",
                    "明天可能会下雨吗？",
                    "我们周末一起去图书馆学习吧！"]
    long_doc = "今天天气很好" * 40  # 240 chars, no punctuation
    segs = list(split_text_segments(long_doc))
    assert "".join(segs) == long_doc
    assert all(8 <= len(s) <= 200 for s in segs)


def test_stream_local_files(tmp_path):
    from prepare_dataset import stream_local_files
    txt = tmp_path / "corpus.txt"
    txt.write_text("你好\n今天天气很好我们一起去公园散步。\n"
                   "明天要去公司开会讨论项目进展！\n", encoding="utf-8")
    jsonl = tmp_path / "corpus.jsonl"
    jsonl.write_text("\n".join([
        json.dumps({"instruction": "请介绍一下你的家乡",
                    "output": "我的家乡在南方一个小城市。"},
                   ensure_ascii=False),
        "not json",
        json.dumps({"instruction": "", "input": None, "output": "短"}),
    ]) + "\n", encoding="utf-8")
    texts = list(stream_local_files([str(txt), str(jsonl)]))
    assert texts == ["今天天气很好我们一起去公园散步。",
                     "明天要去公司开会讨论项目进展！",
                     "我的家乡在南方一个小城市。",
                     "请介绍一下你的家乡"]


def test_run_full_balanced_caps_and_fallback(tok, tmp_path, monkeypatch):
    import prepare_dataset

    def fake_stream_factory(counts, limits):
        def fake_stream_texts(names, text_field=None):
            name = names[0]
            limit = limits.get(name)
            while limit is None or counts.get(name, 0) < limit:
                counts[name] = counts.get(name, 0) + 1
                i = counts[name]
                yield f"今天天气很好我们一起去公园散步第{i}次。"
        return fake_stream_texts

    # balanced: both datasets have unlimited data and share the budget
    counts = {}
    monkeypatch.setattr(prepare_dataset, "stream_texts",
                        fake_stream_factory(counts, {}))
    prepare_dataset.run_full(tmp_path / "balanced", ["a/b", "c/d"],
                             max_samples=40, seed=1)
    meta = json.loads((tmp_path / "balanced" / "meta.json").read_text("utf-8"))
    assert meta["train"]["samples"] + meta["val"]["samples"] == 40
    assert counts["a/b"] >= 10 and counts["c/d"] >= 10
    assert counts["a/b"] <= 21 and counts["c/d"] <= 21

    # fallback: an exhausted early dataset lets the later one fill the budget
    counts = {}
    monkeypatch.setattr(prepare_dataset, "stream_texts",
                        fake_stream_factory(counts, {"tiny/x": 2}))
    prepare_dataset.run_full(tmp_path / "fallback", ["tiny/x", "big/y"],
                             max_samples=40, seed=2)
    meta = json.loads((tmp_path / "fallback" / "meta.json").read_text("utf-8"))
    assert meta["train"]["samples"] + meta["val"]["samples"] == 40
    assert counts["tiny/x"] == 2
    assert counts["big/y"] >= 18

    # explicit per-dataset cap wins over the balanced default
    counts = {}
    monkeypatch.setattr(prepare_dataset, "stream_texts",
                        fake_stream_factory(counts, {}))
    prepare_dataset.run_full(tmp_path / "capped", ["a/b", "c/d"],
                             max_samples=40, seed=3, per_dataset_cap=3)
    meta = json.loads((tmp_path / "capped" / "meta.json").read_text("utf-8"))
    assert meta["train"]["samples"] + meta["val"]["samples"] <= 8
    assert counts["a/b"] <= 3 and counts["c/d"] <= 3


def test_main_cli_defaults(monkeypatch):
    import prepare_dataset
    captured = {}
    monkeypatch.setattr(prepare_dataset, "run_smoke",
                        lambda out_dir, n, seed: captured.update(
                            mode="smoke", n=n))
    monkeypatch.setattr(prepare_dataset, "run_full",
                        lambda out_dir, ds, n, seed, **kw: captured.update(
                            mode="full", datasets=ds, n=n, **kw))

    monkeypatch.setattr(sys, "argv", ["prepare_dataset.py", "--mode", "smoke"])
    prepare_dataset.main()
    assert captured == {"mode": "smoke", "n": 60000}

    captured.clear()
    monkeypatch.setattr(sys, "argv", ["prepare_dataset.py", "--mode", "full"])
    prepare_dataset.main()
    assert captured["datasets"] == DEFAULT_DATASETS
    assert captured["n"] == 5000000
