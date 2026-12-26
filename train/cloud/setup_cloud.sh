#!/usr/bin/env bash
# One-shot setup for AutoDL / Linux RTX 4090 / Moore Threads (MUSA) cloud boxes.
# Run from a fresh checkout of the repo. Re-run is safe (existing assets reused).
set -euo pipefail

export HF_ENDPOINT="${HF_ENDPOINT:-https://hf-mirror.com}"
cd "$(dirname "$0")/../.."   # repo root

# Reuse a CUDA or MUSA (Moore Threads) PyTorch from the system interpreter when available.
if python3 -c "import torch; assert torch.cuda.is_available()" 2>/dev/null \
   || python3 -c "import torch, torch_musa; assert torch.musa.is_available()" 2>/dev/null; then
  python3 -m venv --system-site-packages .venv
  .venv/bin/pip install -U pip wheel
else
  python3 -m venv .venv
  .venv/bin/pip install -U pip wheel
  .venv/bin/pip install torch --index-url https://download.pytorch.org/whl/cu124
fi
.venv/bin/pip install transformers accelerate datasets tokenizers numpy \
  pypinyin gguf pyyaml tqdm sentencepiece

# Local assets in dependency order: rime-ice clone -> lexicon -> tokenizer.
if [ ! -d third_party/rime-ice ]; then
  git clone --depth 1 https://github.com/iDvel/rime-ice.git third_party/rime-ice
fi
if [ ! -f data/lexicon.tsv ]; then
  .venv/bin/python data/download_rime_ice.py
fi
if [ ! -f artifacts/tokenizer/tokenizer.json ]; then
  .venv/bin/python tokenizer/build_tokenizer.py
fi

# llama.cpp quantize/tokenize tools used by train/export_gguf.py.
if [ ! -d third_party/llama.cpp ]; then
  git clone --depth 1 https://github.com/ggerganov/llama.cpp.git third_party/llama.cpp
fi
cmake -B third_party/llama.cpp/build -S third_party/llama.cpp \
  -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=ON -DLLAMA_CURL=OFF
cmake --build third_party/llama.cpp/build \
  --target llama-quantize llama-tokenize -j"$(nproc)"

echo "setup done: run train/cloud/train_cloud.sh to train"
