#!/usr/bin/env python3
"""Build data/lexicon.tsv, data/chars.txt and data/emoji_pinyin.tsv.

Run: .venv/bin/python data/download_rime_ice.py

Sources:
- third_party/rime-ice/cn_dicts/*.dict.yaml (core Simplified Chinese)
- third_party/THUOCL/data/THUOCL_*.txt (domain dicts; freq scaled/capped so
  they enrich rime-ice without drowning out core everyday words)
- third_party/rime-ice/en_dicts/{en.dict.yaml,en_ext.dict.yaml,cn_en.txt}
  (English words and mixed Chinese-English terms keyed by lowercase ASCII)
- third_party/Rime-erciyuan/luna_pinyin.{anime,xkmk}.dict.yaml and
  third_party/rime-dict-ext/luna_pinyin.{anime,movie,music,game,moba,net,chat}.dict.yaml
  (ACG/entertainment dicts; capped freq, 500 default when absent, so they
  enrich without drowning core everyday words)
- third_party/rime-ice/opencc/emoji.txt (keyword -> emoji)

- lexicon.tsv: pinyin<TAB>word<TAB>freq, lowercase space-free Quanpin (ü -> v),
  deduplicated on (pinyin, word) keeping the highest freq.
- chars.txt: one Simplified Chinese character per line, sorted by descending
  frequency (sum of entry freqs of words containing the char).
- emoji_pinyin.tsv: pinyin<TAB>initials<TAB>keyword<TAB>emoji, one row per
  (keyword, emoji) pair, deduplicated preserving order.
"""
from __future__ import annotations

import re
import sys
import urllib.request
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
RIME_CN_DIR = ROOT / "third_party" / "rime-ice" / "cn_dicts"
THUOCL_DIR = ROOT / "third_party" / "THUOCL" / "data"
EN_DICT_DIR = ROOT / "third_party" / "rime-ice" / "en_dicts"
EN_DICT_FILES = ("en.dict.yaml", "en_ext.dict.yaml", "cn_en.txt")
ERCIYUAN_DIR = ROOT / "third_party" / "Rime-erciyuan"
EXT_DICT_DIR = ROOT / "third_party" / "rime-dict-ext"
EXT_DICT_GROUPS = (
    (ERCIYUAN_DIR, ("luna_pinyin.anime.dict.yaml", "luna_pinyin.xkmk.dict.yaml")),
    (EXT_DICT_DIR, (
        "luna_pinyin.anime.dict.yaml",
        "luna_pinyin.movie.dict.yaml",
        "luna_pinyin.music.dict.yaml",
        "luna_pinyin.game.dict.yaml",
        "luna_pinyin.moba.dict.yaml",
        "luna_pinyin.net.dict.yaml",
        "luna_pinyin.chat.dict.yaml",
    )),
)
EMOJI_SRC = ROOT / "third_party" / "rime-ice" / "opencc" / "emoji.txt"
OUT_LEXICON = ROOT / "data" / "lexicon.tsv"
OUT_CHARS = ROOT / "data" / "chars.txt"
OUT_EMOJI = ROOT / "data" / "emoji_pinyin.tsv"
OPENCC_DIR = ROOT / "data" / "opencc"
TS_FILE = OPENCC_DIR / "TSCharacters.txt"
TS_URL = "https://raw.githubusercontent.com/BYVoid/OpenCC/master/data/dictionary/TSCharacters.txt"

DEFAULT_FREQ = 1
THUOCL_FREQ_SCALE = 100
THUOCL_FREQ_CAP = 100_000
EN_FREQ = 1000
EXT_DEFAULT_FREQ = 500
EXT_FREQ_CAP = 50_000
# Han: CJK Unified Ideographs, Ext A, and U+3007 (〇)
HAN_RE = re.compile(r"[一-鿿㐀-䶿〇]")
PY_RE = re.compile(r"^[a-z ]+$")
ASCII_KEY_RE = re.compile(r"^[a-z]+$")
NUM_RE = re.compile(r"^[0-9]+$")


def load_t2s_map() -> dict[str, tuple[str, ...]]:
    if not TS_FILE.is_file():
        OPENCC_DIR.mkdir(parents=True, exist_ok=True)
        print(f"fetching OpenCC TSCharacters.txt -> {TS_FILE}")
        urllib.request.urlretrieve(TS_URL, TS_FILE)
    mapping: dict[str, tuple[str, ...]] = {}
    for line in TS_FILE.read_text(encoding="utf-8").splitlines():
        if not line or line.startswith("#"):
            continue
        parts = line.split("\t")
        if len(parts) == 2:
            mapping[parts[0]] = tuple(parts[1].split())
    return mapping


def is_kept_word(word: str, t2s: dict[str, tuple[str, ...]]) -> bool:
    if not word:
        return False
    for ch in word:
        if not HAN_RE.match(ch):
            return False
        opts = t2s.get(ch)
        if opts and ch not in opts:
            return False  # traditional-only variant
    return True


def iter_entries(path: Path, t2s: dict[str, tuple[str, ...]],
                 default_freq: int = DEFAULT_FREQ):
    """Yield (word, pinyin_or_None, freq) from a rime dict body.

    Supports word<TAB>pinyin<TAB>freq, word<TAB>pinyin, word<TAB>freq
    (tencent.dict.yaml, pinyin generated later via pypinyin) and word alone
    (rime-dict-ext, freq = default_freq).
    """
    in_body = False
    with open(path, encoding="utf-8") as f:
        for raw in f:
            line = raw.rstrip("\n")
            if not in_body:
                if line.strip() == "---":
                    in_body = True
                continue
            s = line.strip()
            if not s or s == "..." or s.startswith("#"):
                continue
            parts = s.split("\t")
            word = parts[0].strip()
            if not word or not is_kept_word(word, t2s):
                continue
            if len(parts) == 3:
                py = parts[1].strip()
                try:
                    freq = int(parts[2].split()[0])
                except ValueError:
                    freq = DEFAULT_FREQ
            elif len(parts) == 2:
                second = parts[1].strip()
                if NUM_RE.match(second):
                    py, freq = None, int(second)
                elif PY_RE.match(second):
                    py, freq = second, default_freq
                else:
                    continue
            elif len(parts) == 1:
                py, freq = None, default_freq
            else:
                continue
            yield word, py, freq


def normalize_pinyin(py: str) -> str:
    return py.replace("ü", "v").replace(" ", "").lower()


def pinyin_for_words(words: list[str]) -> list[str]:
    """pypinyin annotation (Style.NORMAL, ü -> v) for words without pinyin.

    pinyin() is called per word: passing a list would flatten it into
    per-character syllables misaligned with the words.
    """
    from pypinyin import Style, pinyin

    return ["".join(syls[0] for syls in pinyin(w, style=Style.NORMAL, heteronym=False, v_to_u=False))
            for w in words]


def initials_for_words(words: list[str]) -> list[str]:
    from pypinyin import Style, pinyin

    return ["".join(syls[0] for syls in pinyin(w, style=Style.FIRST_LETTER, heteronym=False, v_to_u=False))
            for w in words]


def fill_pinyin(rows):
    no_py = [i for i, (_, py, _) in enumerate(rows) if py is None]
    if no_py:
        for i, py in zip(no_py, pinyin_for_words([rows[i][0] for i in no_py])):
            rows[i] = (rows[i][0], py, rows[i][2])
    return rows


def iter_thuocl(path: Path, t2s: dict[str, tuple[str, ...]]):
    """Yield (word, freq) from a THUOCL file (word<TAB>freq; some use CR, BOM)."""
    with open(path, encoding="utf-8-sig") as f:
        for raw in f:
            parts = raw.rstrip("\n").split("\t")
            if len(parts) < 2:
                continue
            word = parts[0].strip()
            try:
                freq = int(parts[1].strip())
            except ValueError:
                continue
            if is_kept_word(word, t2s):
                yield word, freq

def iter_en_entries(path: Path):
    """Yield (key, word, freq) from rime-ice en dicts / cn_en.txt.

    Drops entries whose code is not lowercase ASCII letters [a-z]+; the
    optional third column (en_ext disambiguation weight) scales EN_FREQ.
    """
    in_body = not path.name.endswith(".yaml")
    with open(path, encoding="utf-8") as f:
        for raw in f:
            line = raw.rstrip("\n")
            s = line.strip()
            if not in_body:
                if s == "...":
                    in_body = True
                continue
            if not s or s.startswith("#"):
                continue
            parts = line.split("\t")
            if len(parts) < 2:
                continue
            word, code = parts[0].strip(), parts[1].strip()
            key = code.lower()
            if not word or not ASCII_KEY_RE.match(key):
                continue
            freq = EN_FREQ
            if len(parts) >= 3:
                try:
                    freq *= int(parts[2].strip())
                except ValueError:
                    pass
            yield key, word, freq


def main() -> None:
    t2s = load_t2s_map()
    dict_files = sorted(RIME_CN_DIR.glob("*.dict.yaml"))
    if not dict_files:
        sys.exit(f"no dict files found in {RIME_CN_DIR}")

    best: dict[tuple[str, str], int] = {}
    total = 0
    for path in dict_files:
        rows = fill_pinyin(list(iter_entries(path, t2s)))
        total += len(rows)
        for word, py, freq in rows:
            py = normalize_pinyin(py)
            if not py:
                continue
            key = (py, word)
            if freq > best.get(key, -1):
                best[key] = freq
        print(f"{path.name}: {len(rows)} entries")
    print(f"rime-ice cn: {len(best)} unique pairs")

    thuocl_files = sorted(THUOCL_DIR.glob("THUOCL_*.txt"))
    if not thuocl_files:
        print(f"THUOCL not found in {THUOCL_DIR}, skipping")
    else:
        words: dict[str, int] = {}
        for path in thuocl_files:
            n = 0
            for word, freq in iter_thuocl(path, t2s):
                n += 1
                if word not in words or freq > words[word]:
                    words[word] = freq
            print(f"{path.name}: {n} entries")
        word_list = list(words)
        added = 0
        for word, py in zip(word_list, pinyin_for_words(word_list)):
            py = normalize_pinyin(py)
            if not ASCII_KEY_RE.match(py):
                continue
            key = (py, word)
            if key not in best:
                added += 1
            freq = max(1, min(words[word] // THUOCL_FREQ_SCALE, THUOCL_FREQ_CAP))
            if freq > best.get(key, -1):
                best[key] = freq
        print(f"THUOCL: {len(word_list)} unique words, {added} new pairs added")

    if not EN_DICT_DIR.is_dir():
        print(f"en_dicts not found in {EN_DICT_DIR}, skipping")
    else:
        added = 0
        for name in EN_DICT_FILES:
            path = EN_DICT_DIR / name
            if not path.is_file():
                continue
            n = 0
            for key, word, freq in iter_en_entries(path):
                n += 1
                pair = (key, word)
                if pair not in best:
                    added += 1
                if freq > best.get(pair, -1):
                    best[pair] = freq
            print(f"{path.name}: {n} entries")
        print(f"en_dicts: {added} new pairs added")

    for d, names in EXT_DICT_GROUPS:
        if not d.is_dir():
            print(f"{d.name} not found in {d}, skipping")
            continue
        for name in names:
            path = d / name
            if not path.is_file():
                continue
            rows = fill_pinyin(list(iter_entries(path, t2s, default_freq=EXT_DEFAULT_FREQ)))
            added = 0
            for word, py, freq in rows:
                py = normalize_pinyin(py)
                if not ASCII_KEY_RE.match(py):
                    continue
                key = (py, word)
                if key not in best:
                    added += 1
                freq = max(1, min(freq, EXT_FREQ_CAP))
                if freq > best.get(key, -1):
                    best[key] = freq
            print(f"{d.name}/{name}: {len(rows)} entries, {added} new pairs added")

    char_freq: Counter[str] = Counter()
    for (_, word), freq in best.items():
        for ch in set(word):
            char_freq[ch] += freq

    OUT_LEXICON.parent.mkdir(parents=True, exist_ok=True)
    with open(OUT_LEXICON, "w", encoding="utf-8") as f:
        for (py, word), freq in sorted(best.items()):
            f.write(f"{py}\t{word}\t{freq}\n")

    chars = [ch for ch, _ in char_freq.most_common() if is_kept_word(ch, t2s)]
    with open(OUT_CHARS, "w", encoding="utf-8") as f:
        f.write("\n".join(chars) + "\n")

    print(f"parsed {total} entries from {len(dict_files)} files")
    print(f"lexicon: {len(best)} unique (pinyin, word) pairs -> {OUT_LEXICON}")
    print(f"chars:   {len(chars)} simplified chars -> {OUT_CHARS}")
    write_emoji_pinyin()


def write_emoji_pinyin() -> int:
    if not EMOJI_SRC.is_file():
        print(f"emoji dict not found in {EMOJI_SRC}, skipping")
        return 0
    pairs: list[tuple[str, str]] = []
    seen: set[tuple[str, str]] = set()
    for raw in EMOJI_SRC.read_text(encoding="utf-8").splitlines():
        parts = raw.split("\t")
        if len(parts) < 2:
            continue
        keyword = parts[0].strip()
        emojis = parts[1].split()[1:]
        if not keyword or not emojis:
            continue
        for emoji in emojis:
            pair = (keyword, emoji)
            if pair not in seen:
                seen.add(pair)
                pairs.append(pair)
    keywords = list(dict.fromkeys(kw for kw, _ in pairs))
    full = [normalize_pinyin(p) for p in pinyin_for_words(keywords)]
    initials = [normalize_pinyin(p) for p in initials_for_words(keywords)]
    lookup = {kw: (f, i) for kw, f, i in zip(keywords, full, initials)}
    OUT_EMOJI.parent.mkdir(parents=True, exist_ok=True)
    with open(OUT_EMOJI, "w", encoding="utf-8") as f:
        for kw, emoji in pairs:
            p, ini = lookup[kw]
            f.write(f"{p}\t{ini}\t{kw}\t{emoji}\n")
    print(f"emoji_pinyin: {len(pairs)} rows -> {OUT_EMOJI}")
    return len(pairs)


if __name__ == "__main__":
    main()
