"""Qwen3 architecture presets for ObjectForest training (SPEC.md section 2.4)."""
from __future__ import annotations

from transformers import Qwen3Config, Qwen3ForCausalLM

VOCAB_SIZE = 8192

COMMON = dict(
    vocab_size=VOCAB_SIZE,
    tie_word_embeddings=True,
    max_position_embeddings=256,
    rms_norm_eps=1e-6,
    rope_theta=10000.0,
    head_dim=64,
    pad_token_id=0,
    bos_token_id=2,
    eos_token_id=1,
)

PRESETS = {
    "tiny": dict(
        hidden_size=384,
        intermediate_size=1024,
        num_hidden_layers=8,
        num_attention_heads=6,
        num_key_value_heads=2,
    ),
    "base": dict(
        hidden_size=512,
        intermediate_size=1408,
        num_hidden_layers=10,
        num_attention_heads=8,
        num_key_value_heads=2,
    ),
}


def build_config(preset: str) -> Qwen3Config:
    if preset not in PRESETS:
        raise ValueError(f"unknown preset {preset!r}, expected one of {sorted(PRESETS)}")
    return Qwen3Config(**COMMON, **PRESETS[preset])


def build_model(preset: str) -> Qwen3ForCausalLM:
    return Qwen3ForCausalLM(build_config(preset))


def count_parameters(model) -> int:
    return sum(p.numel() for p in model.parameters())
