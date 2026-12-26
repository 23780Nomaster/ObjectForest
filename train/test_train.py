"""Tests for train/model_config.py and train/train.py (SPEC.md sections 2.3-2.4)."""
from __future__ import annotations

import json
import math
import sys
import types
from pathlib import Path

import numpy as np
import pytest
import torch

ROOT = Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT))

import model_config  # noqa: E402
import train  # noqa: E402  (train/train.py, script-style import like data/)


def test_tiny_config_and_param_count():
    cfg = model_config.build_config("tiny")
    assert cfg.vocab_size == 8192
    assert cfg.tie_word_embeddings
    assert cfg.max_position_embeddings == 256
    assert cfg.rms_norm_eps == 1e-6
    assert cfg.head_dim == 64
    assert cfg.pad_token_id == 0 and cfg.bos_token_id == 2 and cfg.eos_token_id == 1
    assert (cfg.hidden_size, cfg.intermediate_size, cfg.num_hidden_layers) == (384, 1024, 8)
    assert (cfg.num_attention_heads, cfg.num_key_value_heads) == (6, 2)
    n = model_config.count_parameters(model_config.build_model("tiny"))
    assert 15_000_000 <= n <= 20_000_000


def test_base_config_and_param_count():
    cfg = model_config.build_config("base")
    assert (cfg.hidden_size, cfg.intermediate_size, cfg.num_hidden_layers) == (512, 1408, 10)
    assert (cfg.num_attention_heads, cfg.num_key_value_heads) == (8, 2)
    n = model_config.count_parameters(model_config.build_model("base"))
    assert 30_000_000 <= n <= 36_000_000


def test_unknown_preset_rejected():
    with pytest.raises(ValueError):
        model_config.build_config("huge")


def test_loss_mask_labels():
    ids = [2, 7, 8, 3, 9, 9, 4, 100, 101, 1]
    out_pos = ids.index(4)
    labels = train.mask_labels(ids, out_pos)
    assert labels[:out_pos + 1] == [-100] * (out_pos + 1)   # <= <|out|> masked
    assert labels[out_pos + 1:] == [100, 101, 1]            # target + <|eos|> kept


def test_collate_pads_and_masks():
    long_ids = torch.tensor([2, 7, 3, 9, 4, 100, 101, 1])
    short_ids = torch.tensor([2, 3, 4, 50, 1])
    input_ids, labels = train.collate_batch([(long_ids, 4), (short_ids, 2)])
    assert input_ids.shape == labels.shape == (2, 8)
    assert input_ids[1, 5:].eq(0).all()                     # batch padding = pad id
    assert labels[1, 5:].eq(-100).all()                     # pad positions masked
    assert labels[0, :5].eq(-100).all()                     # <= <|out|> masked
    assert labels[0, 5:].tolist() == [100, 101, 1]          # target + <|eos|> kept
    assert labels[1, 3:5].tolist() == [50, 1]


def write_shard(tmp_path: Path, split: str, n_samples: int, seed: int):
    rng = np.random.default_rng(seed)
    ids_all, offsets, out_pos = [], [0], []
    for _ in range(n_samples):
        ctx_len = int(rng.integers(0, 6))
        py_len = int(rng.integers(2, 8))
        tgt_len = int(rng.integers(1, 5))
        ids = ([2] + rng.integers(6, 8192, ctx_len).tolist()
               + [3] + rng.integers(6, 8192, py_len).tolist()
               + [4] + rng.integers(6, 8192, tgt_len).tolist() + [1])
        out_pos.append(ids.index(4))
        ids_all.extend(ids)
        offsets.append(len(ids_all))
    np.array(ids_all, dtype=np.uint16).tofile(tmp_path / f"{split}_ids.bin")
    np.array(offsets, dtype=np.uint64).tofile(tmp_path / f"{split}_offsets.bin")
    np.array(out_pos, dtype=np.uint16).tofile(tmp_path / f"{split}_out_pos.bin")


def write_meta(tmp_path: Path, n_train: int, n_val: int):
    meta = {
        "mode": "test",
        "vocab_size": 8192,
        "max_seq_len": 256,
        "special_token_ids": {"pad": 0, "eos": 1, "ctx": 2, "py": 3, "out": 4, "unk": 5},
        "train": {"samples": n_train, "ids_file": "train_ids.bin",
                  "offsets_file": "train_offsets.bin", "out_pos_file": "train_out_pos.bin"},
        "val": {"samples": n_val, "ids_file": "val_ids.bin",
                "offsets_file": "val_offsets.bin", "out_pos_file": "val_out_pos.bin"},
    }
    (tmp_path / "meta.json").write_text(json.dumps(meta), encoding="utf-8")


@pytest.fixture()
def shard_dir(tmp_path):
    write_shard(tmp_path, "train", 64, seed=1)
    write_shard(tmp_path, "val", 16, seed=2)
    write_meta(tmp_path, 64, 16)
    return tmp_path


BASE_ARGS = ["--preset", "tiny", "--dtype", "fp32", "--batch-size", "4",
             "--grad-accum", "2", "--lr", "1e-3", "--warmup-steps", "1",
             "--eval-every", "1", "--save-every", "1", "--num-workers", "0",
             "--seed", "0"]


def run_train(shard_dir: Path, out_dir: Path, max_steps: int, resume: bool = False):
    argv = BASE_ARGS + ["--data-dir", str(shard_dir), "--output-dir", str(out_dir),
                        "--max-steps", str(max_steps)]
    if resume:
        argv.append("--resume")
    train.main(argv)


def read_metrics(out_dir: Path) -> list[dict]:
    return [json.loads(line) for line in (out_dir / "metrics.jsonl").read_text().splitlines()]


def test_training_run_and_resume(shard_dir, tmp_path):
    out_dir = tmp_path / "ckpt"
    run_train(shard_dir, out_dir, max_steps=2)

    metrics = read_metrics(out_dir)
    assert [m["step"] for m in metrics] == [1, 2]
    assert all(math.isfinite(m["train_loss"]) for m in metrics)
    assert all(math.isfinite(m["val_loss"]) for m in metrics)

    # checkpoint saved cleanly: HF model + training state + tokenizer for GGUF export
    assert (out_dir / "config.json").exists()
    assert (out_dir / "model.safetensors").exists()
    state = torch.load(out_dir / "training_state.pt", weights_only=False)
    assert state["step"] == 2
    assert (out_dir / "tokenizer.json").exists()

    # resume continues the step count, not restarting from 1
    run_train(shard_dir, out_dir, max_steps=4, resume=True)
    metrics2 = read_metrics(out_dir)
    assert [m["step"] for m in metrics2] == [1, 2, 3, 4]
    assert all(math.isfinite(m["train_loss"]) for m in metrics2[2:])
    final_state = torch.load(out_dir / "training_state.pt", weights_only=False)
    assert final_state["step"] == 4


class FakeDevice:
    def __init__(self, type_: str):
        self.type = type_


def test_select_device_prefers_cuda(monkeypatch):
    monkeypatch.setattr(torch.cuda, "is_available", lambda: True)
    assert train.select_device(1) == torch.device("cuda:1")


def test_select_device_uses_musa(monkeypatch):
    monkeypatch.setattr(torch.cuda, "is_available", lambda: False)
    monkeypatch.setattr(torch, "musa", types.SimpleNamespace(is_available=lambda: True),
                        raising=False)
    captured = {}

    def fake_device(spec):
        captured["spec"] = spec
        return FakeDevice(spec.split(":")[0])

    monkeypatch.setattr(torch, "device", fake_device)
    dev = train.select_device(2)
    assert captured["spec"] == "musa:2"
    assert dev.type == "musa"


def test_select_device_falls_back_to_cpu(monkeypatch):
    monkeypatch.setattr(torch.cuda, "is_available", lambda: False)
    monkeypatch.setattr(train, "has_musa", lambda: False)
    assert train.select_device(0) == torch.device("cpu")


@pytest.mark.parametrize("dev_type,backend", [
    ("cuda", "nccl"), ("musa", "mccl"), ("cpu", "gloo"),
])
def test_select_dist_backend(dev_type, backend):
    assert train.select_dist_backend(FakeDevice(dev_type)) == backend


def test_resolve_dtype_cuda_auto(monkeypatch):
    monkeypatch.setattr(torch.cuda, "is_bf16_supported", lambda: True)
    assert train.resolve_dtype("auto", FakeDevice("cuda")) == torch.bfloat16
    monkeypatch.setattr(torch.cuda, "is_bf16_supported", lambda: False)
    assert train.resolve_dtype("auto", FakeDevice("cuda")) == torch.float16


def test_resolve_dtype_musa_auto(monkeypatch):
    monkeypatch.setattr(torch, "musa", types.SimpleNamespace(
        is_available=lambda: True, is_bf16_supported=lambda: True), raising=False)
    assert train.resolve_dtype("auto", FakeDevice("musa")) == torch.bfloat16
    monkeypatch.setattr(torch, "musa", types.SimpleNamespace(
        is_available=lambda: True, is_bf16_supported=lambda: False), raising=False)
    assert train.resolve_dtype("auto", FakeDevice("musa")) == torch.float16
    # older torch_musa lacking is_bf16_supported assumes bf16 is supported
    monkeypatch.setattr(torch, "musa", types.SimpleNamespace(is_available=lambda: True),
                        raising=False)
    assert train.resolve_dtype("auto", FakeDevice("musa")) == torch.bfloat16


def test_resolve_dtype_cpu_auto(monkeypatch):
    monkeypatch.setattr(train, "supports_bf16", lambda device: True)
    assert train.resolve_dtype("auto", torch.device("cpu")) == torch.float32


@pytest.mark.parametrize("name,dtype", [
    ("bf16", torch.bfloat16), ("fp16", torch.float16), ("fp32", torch.float32),
])
def test_resolve_dtype_explicit(name, dtype):
    assert train.resolve_dtype(name, FakeDevice("musa")) == dtype
