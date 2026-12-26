#!/usr/bin/env bash
# Full dataset build + DDP bf16 training + GGUF export. Requires setup_cloud.sh.
set -euo pipefail

export HF_ENDPOINT="${HF_ENDPOINT:-https://hf-mirror.com}"
cd "$(dirname "$0")/../.."   # repo root

DATA_DIR="${DATA_DIR:-data/processed_full}"
OUT_DIR="${OUT_DIR:-artifacts/checkpoint-base}"
NUM_SAMPLES="${NUM_SAMPLES:-5000000}"
MAX_STEPS="${MAX_STEPS:-20000}"
BATCH_SIZE="${BATCH_SIZE:-64}"
GRAD_ACCUM="${GRAD_ACCUM:-4}"
NUM_GPUS="${NUM_GPUS:-1}"
RESUME="${RESUME:-0}"
LR="${LR:-3e-3}"
DTYPE="${DTYPE:-bf16}"
ATTN_IMPL="${ATTN_IMPL:-auto}"

if [ ! -f "$DATA_DIR/meta.json" ]; then
  .venv/bin/python data/prepare_dataset.py --mode full \
    --num-samples "$NUM_SAMPLES" \
    --outdir "$DATA_DIR"
fi

RESUME_FLAG=""
if [ "$RESUME" = "1" ] && [ -f "$OUT_DIR/training_state.pt" ]; then
  RESUME_FLAG="--resume"
fi

.venv/bin/torchrun --standalone --nproc_per_node="$NUM_GPUS" train/train.py \
  --preset base \
  --data-dir "$DATA_DIR" \
  --output-dir "$OUT_DIR" \
  --dtype "$DTYPE" \
  --attn-impl "$ATTN_IMPL" \
  --max-steps "$MAX_STEPS" \
  --batch-size "$BATCH_SIZE" \
  --grad-accum "$GRAD_ACCUM" \
  --lr "$LR" \
  --min-lr 3e-4 \
  --warmup-steps 2000 \
  --weight-decay 0.1 \
  --eval-every 200 \
  --save-every 2000 \
  --num-workers 8 \
  $RESUME_FLAG

.venv/bin/python train/export_gguf.py \
  --model-dir "$OUT_DIR" \
  --out-dir artifacts/models \
  --name objectforest-base \
  --quant Q8_0
