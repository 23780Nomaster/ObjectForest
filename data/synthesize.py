#!/usr/bin/env python3
"""Pinyin input synthesis per SPEC.md section 4.

Given a Chinese text, slice a commit span (2-16 chars) with 0-64 chars of
preceding left_context, convert the span via pypinyin (Style.NORMAL, ü -> v)
and sample an input style:

  45% unspaced Quanpin        jintiantianqizhenhao
  20% mixed Quanpin+Jianpin   jintian tq zh
  15% pure Jianpin            jttqzh
  10% apostrophe/space        xi'an / jin tian
  10% typo-injected Quanpin   (QWERTY swap / substitution / dropped vowel)

Inline ASCII words/digits are preserved verbatim in every style.
"""
from __future__ import annotations

import random
import re
from typing import Iterable

COMMIT_MIN, COMMIT_MAX = 2, 16
CTX_MAX = 64

STYLES = ["quanpin", "mixed", "jianpin", "apostrophe", "typo"]
STYLE_WEIGHTS = [0.45, 0.20, 0.15, 0.10, 0.10]
VOWELS = "aeiouv"

_ROWS = ["qwertyuiop", "asdfghjkl", "zxcvbnm"]
QWERTY_NEIGHBORS = {}
for _r, _row in enumerate(_ROWS):
    for _c, _k in enumerate(_row):
        _nb = set()
        for _r2 in (_r - 1, _r, _r + 1):
            if 0 <= _r2 < len(_ROWS):
                for _c2 in (_c - 1, _c, _c + 1):
                    if 0 <= _c2 < len(_ROWS[_r2]) and (_r2, _c2) != (_r, _c):
                        _nb.add(_ROWS[_r2][_c2])
        QWERTY_NEIGHBORS[_k] = sorted(_nb)

HAN_RE = re.compile(r"[一-鿿㐀-䶿〇]")
ASCII_RE = re.compile(r"[A-Za-z0-9]+")


def split_segments(text: str) -> list[tuple[str, bool]]:
    """Split text into (segment, is_han) runs; ASCII runs stay intact."""
    segs: list[tuple[str, bool]] = []
    for ch in text:
        if HAN_RE.match(ch):
            if segs and segs[-1][1]:
                segs[-1] = (segs[-1][0] + ch, True)
            else:
                segs.append((ch, True))
        elif segs and not segs[-1][1] and (ch.isascii() and not ch.isspace()):
            segs[-1] = (segs[-1][0] + ch, False)
        else:
            segs.append((ch, False))
    return segs


def syllables_for_han(run: str) -> list[str]:
    from pypinyin import Style, pinyin
    out = []
    for syls in pinyin(run, style=Style.NORMAL, heteronym=False):
        out.append("".join(syls).replace("ü", "v"))
    return out


def span_syllables(span: str) -> list[list[str] | str]:
    """Per-segment parts: pinyin syllable lists for Han runs, verbatim ASCII."""
    parts: list[list[str] | str] = []
    for seg, is_han in split_segments(span):
        if is_han:
            parts.append(syllables_for_han(seg))
        elif ASCII_RE.fullmatch(seg):
            parts.append(seg)
        else:
            for ch in seg:
                parts.append(ch)
    return parts


def join_pinyin(parts: list[list[str] | str], syl_of) -> str:
    """Join parts with a space only at pinyin<->verbatim boundaries."""
    out: list[str] = []
    prev_py = False
    for part in parts:
        if isinstance(part, list):
            run = "".join(syl_of(s) for s in part)
            if out and not prev_py:
                out.append(" ")
            out.append(run)
            prev_py = True
        else:
            if out:
                out.append(" ")
            out.append(part)
            prev_py = False
    return "".join(out)


def _initial(syl: str) -> str:
    return syl[0]


def style_quanpin(parts) -> str:
    return join_pinyin(parts, lambda s: s)


def style_jianpin(parts) -> str:
    return join_pinyin(parts, _initial)


def style_mixed(parts, rng: random.Random) -> str:
    def syl_of(s):
        return _initial(s) if rng.random() < 0.5 else s
    return join_pinyin(parts, syl_of)


def style_apostrophe(parts) -> str:
    out: list[str] = []
    for part in parts:
        if isinstance(part, list):
            for i, s in enumerate(part):
                if i == 0 and out and out[-1] not in (" ",):
                    out.append(" ")
                elif i > 0:
                    out.append("'" if s[0] in "aoev" else " ")
                out.append(s)
        else:
            if out:
                out.append(" ")
            out.append(part)
    return "".join(out)


def _pinyin_positions(parts: list[list[str] | str]) -> list[int]:
    """Indices of pinyin letters in the string join_pinyin produces."""
    py_positions: list[int] = []
    pos = 0
    prev_py = False
    for part in parts:
        if isinstance(part, list):
            run = "".join(part)
            if pos > 0 and not prev_py:
                pos += 1  # boundary space
            for _ in run:
                py_positions.append(pos)
                pos += 1
            prev_py = True
        else:
            if pos > 0:
                pos += 1
            pos += len(part)
            prev_py = False
    return py_positions


def inject_typo(quanpin: str, parts: list[list[str] | str], rng: random.Random) -> str:
    """One QWERTY typo (adjacent swap, adjacent substitution, dropped vowel)
    applied inside pinyin runs only; verbatim segments are untouchable."""
    chars = list(quanpin)
    py_positions = _pinyin_positions(parts)
    for _ in range(50):
        kind = rng.choice(["swap", "sub", "drop"])
        i = rng.choice(py_positions)
        if kind == "swap":
            if i + 1 in py_positions:
                chars[i], chars[i + 1] = chars[i + 1], chars[i]
                return "".join(chars)
        elif kind == "sub":
            nb = QWERTY_NEIGHBORS.get(chars[i])
            if nb:
                chars[i] = rng.choice(nb)
                return "".join(chars)
        else:  # drop a vowel, keep the syllable non-empty
            if chars[i] in VOWELS and ((i - 1) in py_positions or (i + 1) in py_positions):
                del chars[i]
                return "".join(chars)
    return quanpin  # unreachable for well-formed input; keep original


def choose_span(text: str, rng: random.Random) -> tuple[int, int]:
    """Random (start, end) for a 2-16 char commit span containing Han chars,
    snapped outward so ASCII words are never cut in half."""
    n = len(text)
    for _ in range(50):
        start = rng.randrange(max(0, n - COMMIT_MIN + 1))
        max_len = min(COMMIT_MAX, n - start)
        if max_len < COMMIT_MIN:
            continue
        end = start + rng.randrange(COMMIT_MIN, max_len + 1)
        # snap to ASCII segment boundaries
        while start > 0 and text[start - 1].isascii() and not text[start - 1].isspace():
            start -= 1
        while end < n and text[end - 1].isascii() and not text[end - 1].isspace():
            end += 1
        if end - start > COMMIT_MAX:
            continue
        span = text[start:end]
        if HAN_RE.search(span) and len(span) >= COMMIT_MIN:
            return start, end
    raise ValueError(f"no valid span in {text!r}")


def choose_style(rng: random.Random) -> str:
    return rng.choices(STYLES, weights=STYLE_WEIGHTS)[0]


def pinyin_for_span(span: str, style: str, rng: random.Random) -> str:
    parts = span_syllables(span)
    if style == "quanpin":
        out = style_quanpin(parts)
    elif style == "jianpin":
        out = style_jianpin(parts)
    elif style == "mixed":
        out = style_mixed(parts, rng)
    elif style == "apostrophe":
        out = style_apostrophe(parts)
    elif style == "typo":
        out = inject_typo(style_quanpin(parts), parts, rng)
    else:
        raise ValueError(style)
    return out


def synthesize_sample(text: str, rng: random.Random, style: str | None = None,
                      span: tuple[int, int] | None = None) -> dict:
    """One training sample {context, pinyin, target} from a text line."""
    start, end = span if span is not None else choose_span(text, rng)
    target = text[start:end]
    context = text[max(0, start - CTX_MAX):start]
    pinyin = pinyin_for_span(target, style or choose_style(rng), rng)
    return {"context": context, "pinyin": pinyin, "target": target}


def synthesize_many(texts: Iterable[str], rng: random.Random,
                    samples_per_text: int = 1) -> list[dict]:
    return [s for text in texts
            for s in (synthesize_sample(text, rng) for _ in range(samples_per_text))]
