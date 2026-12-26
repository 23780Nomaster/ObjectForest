#!/usr/bin/env bash
# Stages all-in-one Android IME assets + SQLite amalgamation into frontend/android/.
# Idempotent: skips work already done, safe to re-run.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
ASSETS="$SCRIPT_DIR/app/src/main/assets"
SQLITE_DIR="$SCRIPT_DIR/app/src/main/cpp/sqlite3"

MODEL_SRC="$ROOT/artifacts/models/objectforest-base-q8_0.gguf"
LEXICON_SRC="$ROOT/data/lexicon.tsv"
EMOJI_SRC="$ROOT/data/emoji_pinyin.tsv"
SQLITE_URL="https://www.sqlite.org/2024/sqlite-amalgamation-3470200.zip"
SQLITE_VER="3470200"

mkdir -p "$ASSETS" "$SCRIPT_DIR/app/src/main/cpp"

# 1. Model (34 MB q8_0 GGUF)
if [[ -f "$MODEL_SRC" ]]; then
  if [[ ! -f "$ASSETS/objectforest-base-q8_0.gguf" || "$MODEL_SRC" -nt "$ASSETS/objectforest-base-q8_0.gguf" ]]; then
    echo "[assets] copying model ($(du -h "$MODEL_SRC" | cut -f1))"
    cp -f "$MODEL_SRC" "$ASSETS/objectforest-base-q8_0.gguf"
  else
    echo "[assets] model up to date"
  fi
else
  echo "[assets] ERROR: model not found: $MODEL_SRC" >&2
  exit 1
fi

# 2. Lexicon gzipped (~19 MB)
if [[ -f "$LEXICON_SRC" ]]; then
  if [[ ! -f "$ASSETS/lexicon.tsv.gz" || "$LEXICON_SRC" -nt "$ASSETS/lexicon.tsv.gz" ]]; then
    echo "[assets] gzipping lexicon ($(du -h "$LEXICON_SRC" | cut -f1))..."
    gzip -9 -n -c "$LEXICON_SRC" > "$ASSETS/lexicon.tsv.gz.tmp"
    mv -f "$ASSETS/lexicon.tsv.gz.tmp" "$ASSETS/lexicon.tsv.gz"
    echo "[assets] lexicon.tsv.gz: $(du -h "$ASSETS/lexicon.tsv.gz" | cut -f1)"
  else
    echo "[assets] lexicon.tsv.gz up to date"
  fi
else
  echo "[assets] ERROR: lexicon not found: $LEXICON_SRC" >&2
  exit 1
fi

# 3. Emoji pinyin table (~166 KB)
if [[ -f "$EMOJI_SRC" ]]; then
  if [[ ! -f "$ASSETS/emoji_pinyin.tsv" || "$EMOJI_SRC" -nt "$ASSETS/emoji_pinyin.tsv" ]]; then
    cp -f "$EMOJI_SRC" "$ASSETS/emoji_pinyin.tsv"
    echo "[assets] copied emoji_pinyin.tsv"
  else
    echo "[assets] emoji_pinyin.tsv up to date"
  fi
else
  echo "[assets] WARN: emoji table not found: $EMOJI_SRC (built-in fallback emojis will be used)" >&2
fi

# 4. SQLite amalgamation (NDK does not ship libsqlite3)
if [[ -f "$SQLITE_DIR/sqlite3.c" && -f "$SQLITE_DIR/sqlite3.h" ]]; then
  echo "[assets] sqlite3 amalgamation present"
else
  echo "[assets] downloading sqlite amalgamation $SQLITE_VER..."
  TMPDIR="$(mktemp -d)"
  trap 'rm -rf "$TMPDIR"' EXIT
  ZIP="$TMPDIR/sqlite.zip"
  if command -v curl >/dev/null 2>&1; then
    curl -fsSL "$SQLITE_URL" -o "$ZIP"
  else
    wget -q "$SQLITE_URL" -O "$ZIP"
  fi
  if command -v unzip >/dev/null 2>&1; then
    unzip -q "$ZIP" -d "$TMPDIR"
  else
    python3 -m zipfile -e "$ZIP" "$TMPDIR"
  fi
  SRC="$TMPDIR/sqlite-amalgamation-$SQLITE_VER"
  [[ -d "$SRC" ]] || SRC="$(find "$TMPDIR" -maxdepth 1 -type d -name 'sqlite-amalgamation-*' | head -1)"
  mkdir -p "$SQLITE_DIR"
  cp -f "$SRC/sqlite3.c" "$SRC/sqlite3.h" "$SQLITE_DIR/"
  [[ -f "$SRC/sqlite3ext.h" ]] && cp -f "$SRC/sqlite3ext.h" "$SQLITE_DIR/"
  echo "[assets] sqlite3 amalgamation installed in $SQLITE_DIR"
fi

echo "[assets] done."
ls -lh "$ASSETS"
