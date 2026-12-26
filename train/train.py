#!/usr/bin/env python3
"""Train ObjectForest pinyin IME models on memory-mapped shards.

Shard format (written by data/prepare_dataset.py):
  {split}_ids.bin     uint16 flat token ids, samples packed back-to-back
  {split}_offsets.bin uint64 array of length N+1: start index of each sample
                      (last entry = total id count)
  {split}_out_pos.bin uint16 array of length N: index of <|out|> per sample
  meta.json           vocab_size, max_seq_len, special token ids, file layout

Loss is computed only on tokens strictly after <|out|> up to and including
<|eos|>; everything up to <|out|> and all batch-padding is masked to -100.

Single-GPU:  .venv/bin/python train/train.py --preset tiny ...
Multi-GPU:   .venv/bin/torchrun --standalone --nproc_per_node=N train/train.py ...
"""
from __future__ import annotations

import argparse
import json
import math
import os
import random
import shutil
import sys
from contextlib import nullcontext
from pathlib import Path

import numpy as np
import torch
import torch.distributed as dist
try:
    import torch_musa  # noqa: F401  # registers the musa backend on torch
except ImportError:
    pass
from torch.nn.parallel import DistributedDataParallel as DDP
from torch.utils.data import DataLoader, Dataset, Sampler
from transformers import Qwen3ForCausalLM

from model_config import VOCAB_SIZE, PRESETS, build_model, count_parameters

ROOT = Path(__file__).resolve().parent.parent
TOKENIZER_DIR = ROOT / "artifacts" / "tokenizer"


def has_musa() -> bool:
    return hasattr(torch, "musa") and torch.musa.is_available()


def select_device(local_rank: int) -> torch.device:
    if torch.cuda.is_available():
        return torch.device(f"cuda:{local_rank}")
    if has_musa():
        return torch.device(f"musa:{local_rank}")
    return torch.device("cpu")


def select_dist_backend(device: torch.device) -> str:
    return {"cuda": "nccl", "musa": "mccl"}.get(device.type, "gloo")


def supports_bf16(device: torch.device) -> bool:
    if device.type == "cuda":
        return torch.cuda.is_bf16_supported()
    if device.type == "musa":
        return bool(getattr(torch.musa, "is_bf16_supported", lambda: True)())
    return False


def set_device(device: torch.device) -> None:
    if device.type == "cuda":
        torch.cuda.set_device(device)
    elif device.type == "musa" and hasattr(torch, "musa"):
        torch.musa.set_device(device)


def seed_device(seed: int, device: torch.device) -> None:
    if device.type == "cuda":
        torch.cuda.manual_seed_all(seed)
    elif device.type == "musa" and hasattr(torch, "musa"):
        torch.musa.manual_seed_all(seed)


def setup_ddp(world_size: int, device: torch.device) -> None:
    if world_size > 1:
        dist.init_process_group(backend=select_dist_backend(device))


def cleanup_ddp(world_size: int) -> None:
    if world_size > 1 and dist.is_initialized():
        dist.destroy_process_group()


def make_autocast(device: torch.device, dtype: torch.dtype):
    if device.type == "musa":
        if dtype == torch.float32:
            return nullcontext()
        try:
            return torch.amp.autocast(device_type="musa", dtype=dtype)
        except (RuntimeError, TypeError, ValueError):
            return torch.musa.amp.autocast(dtype=dtype)
    return torch.autocast(device_type=device.type, dtype=dtype,
                          enabled=dtype != torch.float32)


def make_grad_scaler(device: torch.device, dtype: torch.dtype):
    enabled = dtype == torch.float16
    if device.type == "musa":
        try:
            return torch.amp.GradScaler("musa", enabled=enabled)
        except (RuntimeError, TypeError, ValueError, AttributeError):
            return torch.musa.amp.GradScaler(enabled=enabled)
    return torch.amp.GradScaler("cuda", enabled=enabled and device.type == "cuda")


def mask_labels(ids, out_pos: int, ignore_index: int = -100):
    """Loss target for one sample: -100 up to and including <|out|>, ids after."""
    return [ignore_index] * (out_pos + 1) + list(ids[out_pos + 1:])


class ShardDataset(Dataset):
    def __init__(self, data_dir: Path, split: str, meta: dict):
        self.ids = np.memmap(data_dir / meta[split]["ids_file"], dtype="uint16", mode="r")
        self.offsets = np.memmap(data_dir / meta[split]["offsets_file"], dtype="uint64", mode="r")
        self.out_pos = np.memmap(data_dir / meta[split]["out_pos_file"], dtype="uint16", mode="r")
        self.n = int(meta[split]["samples"])
        assert self.offsets.shape[0] == self.n + 1, "offsets file must have N+1 entries"
        assert self.out_pos.shape[0] == self.n, "out_pos file must have N entries"

    def __len__(self) -> int:
        return self.n

    def __getitem__(self, i: int) -> tuple[torch.Tensor, int]:
        start, end = int(self.offsets[i]), int(self.offsets[i + 1])
        ids = torch.from_numpy(self.ids[start:end].astype(np.int64))
        return ids, int(self.out_pos[i])


def load_shard(data_dir: Path, split: str) -> ShardDataset:
    data_dir = Path(data_dir)
    meta_path = data_dir / "meta.json"
    if not meta_path.exists():
        raise FileNotFoundError(
            f"{meta_path} not found — run data/prepare_dataset.py first")
    meta = json.loads(meta_path.read_text(encoding="utf-8"))
    if meta.get("vocab_size") != VOCAB_SIZE:
        raise ValueError(f"{meta_path}: vocab_size={meta.get('vocab_size')}, expected {VOCAB_SIZE}")
    special = meta.get("special_token_ids", {})
    if special.get("pad") != 0 or special.get("eos") != 1:
        raise ValueError(f"{meta_path}: expected pad=0 and eos=1, got {special}")
    return ShardDataset(data_dir, split, meta)


def collate_batch(samples: list[tuple[torch.Tensor, int]],
                  pad_token_id: int = 0) -> tuple[torch.Tensor, torch.Tensor]:
    max_len = max(len(ids) for ids, _ in samples)
    input_ids = torch.full((len(samples), max_len), pad_token_id, dtype=torch.long)
    labels = torch.full((len(samples), max_len), -100, dtype=torch.long)
    for i, (ids, out_pos) in enumerate(samples):
        input_ids[i, :len(ids)] = ids
        labels[i, out_pos + 1:len(ids)] = ids[out_pos + 1:]
    return input_ids, labels


class InfiniteSampler(Sampler):
    """Endless sample indices, shuffled per epoch, sharded per DDP rank."""

    def __init__(self, n: int, rank: int = 0, world_size: int = 1,
                 shuffle: bool = True, seed: int = 0):
        self.n, self.rank, self.world_size = n, rank, world_size
        self.shuffle, self.seed = shuffle, seed

    def __iter__(self):
        g = torch.Generator().manual_seed(self.seed)
        while True:
            perm = torch.randperm(self.n, generator=g).tolist() if self.shuffle \
                else list(range(self.n))
            yield from perm[self.rank::self.world_size]


def resolve_dtype(name: str, device: torch.device) -> torch.dtype:
    if name == "auto":
        if device.type in ("cuda", "musa"):
            name = "bf16" if supports_bf16(device) else "fp16"
        else:
            name = "fp32"
    return {"bf16": torch.bfloat16, "fp16": torch.float16, "fp32": torch.float32}[name]


def dist_info() -> tuple[int, int, int]:
    return (int(os.environ.get("RANK", 0)), int(os.environ.get("WORLD_SIZE", 1)),
            int(os.environ.get("LOCAL_RANK", 0)))


def make_scheduler(optimizer, lr: float, min_lr: float,
                   warmup_steps: int, max_steps: int):
    def lr_lambda(step: int) -> float:
        if step < warmup_steps:
            return step / max(1, warmup_steps)
        t = (step - warmup_steps) / max(1, max_steps - warmup_steps)
        return (min_lr + (lr - min_lr) * 0.5 * (1.0 + math.cos(math.pi * t))) / lr

    return torch.optim.lr_scheduler.LambdaLR(optimizer, lr_lambda)


def build_loader(ds: ShardDataset, args, rank: int, world_size: int,
                 shuffle: bool, device: torch.device) -> DataLoader:
    sampler = InfiniteSampler(len(ds), rank, world_size, shuffle=shuffle,
                              seed=args.seed) if shuffle else None
    return DataLoader(ds, batch_size=args.batch_size, sampler=sampler, shuffle=False,
                      collate_fn=collate_batch, num_workers=args.num_workers,
                      pin_memory=device.type == "cuda", drop_last=False)


def save_checkpoint(model, optimizer, scheduler, scaler, step: int, output_dir: Path):
    output_dir.mkdir(parents=True, exist_ok=True)
    model.save_pretrained(output_dir)
    state = {
        "step": step,
        "optimizer": optimizer.state_dict(),
        "scheduler": scheduler.state_dict(),
        "scaler": scaler.state_dict() if scaler.is_enabled() else None,
        "rng": {
            "torch": torch.get_rng_state(),
            "cuda": torch.cuda.get_rng_state_all() if torch.cuda.is_available() else [],
            "numpy": np.random.get_state(),
            "python": random.getstate(),
        },
    }
    torch.save(state, output_dir / "training_state.pt")


def load_checkpoint(optimizer, scheduler, scaler, output_dir: Path) -> int:
    state_path = output_dir / "training_state.pt"
    if not state_path.exists():
        raise FileNotFoundError(f"{state_path} not found — cannot --resume")
    state = torch.load(state_path, weights_only=False)
    optimizer.load_state_dict(state["optimizer"])
    scheduler.load_state_dict(state["scheduler"])
    if state.get("scaler") and scaler.is_enabled():
        scaler.load_state_dict(state["scaler"])
    torch.set_rng_state(state["rng"]["torch"])
    if state["rng"]["cuda"] and torch.cuda.is_available():
        torch.cuda.set_rng_state_all(state["rng"]["cuda"])
    np.random.set_state(state["rng"]["numpy"])
    random.setstate(state["rng"]["python"])
    return int(state["step"])


@torch.no_grad()
def evaluate(model, val_loader: DataLoader, device: torch.device, dt: torch.dtype,
             max_samples: int = 256) -> float:
    model.eval()
    total, n, seen = 0.0, 0, 0
    for input_ids, labels in val_loader:
        if seen >= max_samples:
            break
        seen += input_ids.size(0)
        input_ids, labels = input_ids.to(device), labels.to(device)
        with make_autocast(device, dt):
            loss = model(input_ids=input_ids, attention_mask=input_ids.ne(0),
                         labels=labels).loss
        total += float(loss) * input_ids.size(0)
        n += input_ids.size(0)
    model.train()
    return total / n


def log_metrics(metrics_path: Path, step: int, train_loss: float,
                val_loss: float | None, lr: float):
    entry = {"step": step, "train_loss": round(train_loss, 6),
             "val_loss": round(val_loss, 6) if val_loss is not None else None,
             "lr": lr}
    with open(metrics_path, "a", encoding="utf-8") as f:
        f.write(json.dumps(entry) + "\n")


def parse_args(argv=None) -> argparse.Namespace:
    p = argparse.ArgumentParser(description="Train an ObjectForest Qwen3 model")
    p.add_argument("--preset", choices=sorted(PRESETS), default="base")
    p.add_argument("--data-dir", required=True)
    p.add_argument("--output-dir", required=True)
    p.add_argument("--max-steps", type=int, default=20000)
    p.add_argument("--batch-size", type=int, default=32)
    p.add_argument("--grad-accum", type=int, default=4)
    p.add_argument("--lr", type=float, default=3e-3)
    p.add_argument("--min-lr", type=float, default=3e-4)
    p.add_argument("--warmup-steps", type=int, default=500)
    p.add_argument("--weight-decay", type=float, default=0.1)
    p.add_argument("--eval-every", type=int, default=200)
    p.add_argument("--save-every", type=int, default=1000)
    p.add_argument("--resume", action="store_true")
    p.add_argument("--seed", type=int, default=42)
    p.add_argument("--num-workers", type=int, default=2)
    p.add_argument("--dtype", choices=["auto", "bf16", "fp16", "fp32"], default="auto")
    p.add_argument("--attn-impl", choices=["auto", "eager", "sdpa"], default="auto")
    return p.parse_args(argv)


def main(argv=None):
    args = parse_args(argv)
    rank, world_size, local_rank = dist_info()
    device = select_device(local_rank)
    set_device(device)
    setup_ddp(world_size, device)
    dt = resolve_dtype(args.dtype, device)

    torch.manual_seed(args.seed)
    seed_device(args.seed, device)
    random.seed(args.seed)
    np.random.seed(args.seed)

    output_dir = Path(args.output_dir)
    output_dir.mkdir(parents=True, exist_ok=True)
    train_ds = load_shard(Path(args.data_dir), "train")
    val_ds = load_shard(Path(args.data_dir), "val")

    if (output_dir / "config.json").exists():
        model = Qwen3ForCausalLM.from_pretrained(
            output_dir, torch_dtype=None if dt == torch.float32 else dt)
    else:
        model = build_model(args.preset)
        if dt != torch.float32:
            model = model.to(dtype=dt)
    if args.attn_impl != "auto":
        model.config._attn_implementation = args.attn_impl
    model = model.to(device)
    if world_size > 1:
        device_ids = [local_rank] if device.type in ("cuda", "musa") else None
        model = DDP(model, device_ids=device_ids, find_unused_parameters=False)
    raw_model = model.module if world_size > 1 else model

    optimizer = torch.optim.AdamW(model.parameters(), lr=args.lr,
                                  weight_decay=args.weight_decay,
                                  betas=(0.9, 0.95), eps=1e-8)
    scheduler = make_scheduler(optimizer, args.lr, args.min_lr,
                               args.warmup_steps, args.max_steps)
    scaler = make_grad_scaler(device, dt)

    start_step = load_checkpoint(optimizer, scheduler, scaler, output_dir) \
        if args.resume else 0

    train_loader = build_loader(train_ds, args, rank, world_size, shuffle=True,
                                device=device)
    val_loader = build_loader(val_ds, args, rank, world_size, shuffle=False,
                              device=device)
    train_it = iter(train_loader)
    for _ in range(start_step * args.grad_accum):  # replay position after resume
        next(train_it)

    metrics_path = output_dir / "metrics.jsonl"
    if rank == 0:
        print(f"rank {rank}/{world_size}: preset={args.preset} "
              f"params={count_parameters(raw_model):,} dtype={dt} "
              f"steps={start_step}->{args.max_steps} on {device}")

    for step in range(start_step, args.max_steps):
        step_loss = 0.0
        optimizer.zero_grad(set_to_none=True)
        for _ in range(args.grad_accum):
            input_ids, labels = next(train_it)
            input_ids, labels = input_ids.to(device), labels.to(device)
            with make_autocast(device, dt):
                loss = model(input_ids=input_ids, attention_mask=input_ids.ne(0),
                             labels=labels).loss
            step_loss += float(loss.detach())
            (loss / args.grad_accum).backward()
        scaler.unscale_(optimizer)
        torch.nn.utils.clip_grad_norm_(model.parameters(), 1.0)
        scaler.step(optimizer)
        scaler.update()
        scheduler.step()

        if rank == 0:
            step1 = step + 1
            val_loss = evaluate(model, val_loader, device, dt) \
                if step1 % args.eval_every == 0 else None
            if step1 % args.save_every == 0:
                save_checkpoint(raw_model, optimizer, scheduler, scaler, step1, output_dir)
            log_metrics(metrics_path, step1, step_loss / args.grad_accum,
                        val_loss, scheduler.get_last_lr()[0])

    if rank == 0:
        save_checkpoint(raw_model, optimizer, scheduler, scaler, args.max_steps,
                        output_dir)
        if TOKENIZER_DIR.is_dir():  # so convert_hf_to_gguf.py works on output_dir
            shutil.copytree(TOKENIZER_DIR, output_dir, dirs_exist_ok=True)
        print(f"training finished: {args.max_steps} steps, model in {output_dir}")

    cleanup_ddp(world_size)


if __name__ == "__main__":
    sys.exit(main())
