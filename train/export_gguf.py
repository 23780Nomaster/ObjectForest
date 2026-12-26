#!/usr/bin/env python3
"""Export an ObjectForest HF checkpoint to GGUF and verify strict token-ID parity.

The ObjectForest tokenizer is a custom single-character ByteLevel BPE
(ByteLevel(add_prefix_space=False, use_regex=False) + isolated Split for specials).
Its chkhsh fingerprint is not in llama.cpp's convert_hf_to_gguf.py hash table, so
TextModel.get_vocab_base_pre() raises NotImplementedError. We run the conversion through a
temporary wrapper that patches that method in memory to return "qwen2" — llama.cpp's
pre-tokenizer for the HF ByteLevel regex. Every ObjectForest token is a single codepoint
(BPE merges never cross codepoint boundaries), so codepoint-boundary splitting reproduces
the exact same token IDs. third_party/llama.cpp stays untouched.
"""
from __future__ import annotations

import argparse
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
LLAMA_CPP = REPO / "third_party" / "llama.cpp"
VENV_PYTHON = REPO / ".venv" / "bin" / "python"
TOKENIZER_DIR = REPO / "artifacts" / "tokenizer"
QUANTIZE_BIN = LLAMA_CPP / "build" / "bin" / "llama-quantize"
TOKENIZE_BIN = LLAMA_CPP / "build" / "bin" / "llama-tokenize"

TOKENIZER_FILES = (
    "tokenizer.json",
    "tokenizer_config.json",
    "vocab.json",
    "merges.txt",
    "special_tokens_map.json",
)

# llama.cpp pre-tokenizer matching the HF ByteLevel regex (see module docstring).
PRE_TOKENIZER = "qwen2"

PARITY_STRINGS = [
    "<|ctx|>今天天气<|py|>zhenhao<|out|>真好<|eos|>",
    "<|ctx|>我想去<|py|>xi'an<|out|>西安<|eos|>",
    "<|ctx|><|py|>jttq<|out|>今天天气<|eos|>",
    "<|ctx|>用Python<|py|>xieyige<|out|>写一个<|eos|>",
    "<|ctx|>Hello world!<|py|>nihao<|out|>你好！<|eos|>",
    # stress: whitespace control bytes, emoji byte fallback, digits/punct, contractions,
    # rare Chinese byte fallback, leading/trailing spaces
    "<|ctx|>\t\ttabs and\nnewlines\r\n<|py|>x<|out|>y<|eos|>",
    "<|ctx|>🚀😶‍🌫️✅ emoji<|py|>a<|out|>好<|eos|>",
    "<|ctx|>3.14159 100% $5<|py|>p<|out|>派<|eos|>",
    "<|ctx|>We'Ve 'RE a'lL<|py|>w<|out|>我们<|eos|>",
    "<|ctx|>龘靐齉<|py|>z<|out|>字<|eos|>",
    "<|ctx|> x<|py|>y<|out|> y <|eos|>",
]


def parse_args() -> argparse.Namespace:
    p = argparse.ArgumentParser(description="Export ObjectForest checkpoint to GGUF")
    p.add_argument("--model-dir", default=str(REPO / "artifacts" / "checkpoints" / "smoke"))
    p.add_argument("--out-dir", default=str(REPO / "artifacts" / "models"))
    p.add_argument("--name", default="objectforest-smoke")
    p.add_argument("--quant", default="Q8_0")
    p.add_argument("--skip-parity", action="store_true", help="skip token-ID parity check")
    return p.parse_args()


def stage_model_dir(model_dir: Path, tmp: Path) -> Path:
    """Copy checkpoint + tokenizer files into a fresh dir so the live checkpoint is untouched."""
    config = model_dir / "config.json"
    if not config.is_file():
        sys.exit(f"error: {config} not found — is training finished?")
    staged = tmp / "hf_model"
    staged.mkdir()
    for name in ("config.json", "generation_config.json"):
        src = model_dir / name
        if src.is_file():
            shutil.copy2(src, staged / name)
    for f in model_dir.glob("*.safetensors"):
        shutil.copy2(f, staged / f.name)
    for name in TOKENIZER_FILES:
        src = TOKENIZER_DIR / name
        if not src.is_file():
            sys.exit(f"error: missing tokenizer file {src}")
        shutil.copy2(src, staged / name)
    return staged


def run_conversion(staged: Path, out_path: Path, tmp: Path) -> None:
    wrapper = tmp / "convert_patched.py"
    wrapper.write_text(
        f"""import sys
sys.path.insert(0, {str(LLAMA_CPP)!r})
from conversion.base import TextModel
# ObjectForest's chkhsh is unknown to llama.cpp; force the ByteLevel pre-tokenizer.
TextModel.get_vocab_base_pre = lambda self, tokenizer: {PRE_TOKENIZER!r}
import convert_hf_to_gguf
convert_hf_to_gguf.main()
""",
        encoding="utf-8",
    )
    subprocess.run(
        [str(VENV_PYTHON), str(wrapper), str(staged), "--outfile", str(out_path), "--outtype", "f16"],
        check=True,
    )


def run_quantize(fp16_path: Path, q_path: Path, quant: str) -> None:
    subprocess.run([str(QUANTIZE_BIN), str(fp16_path), str(q_path), quant], check=True)


def hf_token_ids(model_dir: Path, strings: list[str]) -> list[list[int]]:
    code = (
        "import sys\n"
        "from transformers import AutoTokenizer\n"
        f"tok = AutoTokenizer.from_pretrained({str(model_dir)!r})\n"
        "for s in sys.argv[1:]:\n"
        "    print(','.join(map(str, tok.encode(s, add_special_tokens=False))))\n"
    )
    r = subprocess.run(
        [str(VENV_PYTHON), "-c", code, *strings],
        capture_output=True, check=True, text=True,
    )
    lines = r.stdout.splitlines()
    assert len(lines) == len(strings), f"expected {len(strings)} lines, got {len(lines)}"
    return [[int(x) for x in line.split(",") if x] for line in lines]


def parse_llama_ids(out: str) -> list[int]:
    """Parse llama-tokenize --ids output ('[1, 2, 3]') into a list."""
    return [int(x) for x in out.strip().strip("[]").split(",") if x.strip()]


def llama_token_ids(gguf_path: Path, text: str) -> list[int]:
    r = subprocess.run(
        [str(TOKENIZE_BIN), "-m", str(gguf_path), "--stdin", "--ids", "--no-bos"],
        input=text.encode(), capture_output=True, check=True,
    )
    return parse_llama_ids(r.stdout.decode())


def check_parity(hf_dir: Path, gguf_path: Path, strings: list[str]) -> None:
    hf_batch = hf_token_ids(hf_dir, strings)
    failures = 0
    for text, hf_ids in zip(strings, hf_batch):
        ll_ids = llama_token_ids(gguf_path, text)
        if hf_ids != ll_ids:
            failures += 1
            print(f"MISMATCH {text!r}")
            print(f"  HF:    {hf_ids}")
            print(f"  llama: {ll_ids}")
    if failures:
        sys.exit(f"token-ID parity FAILED: {failures}/{len(strings)} strings differ")
    print(f"token-ID parity OK: {len(strings)}/{len(strings)} strings identical")


def main() -> None:
    args = parse_args()
    model_dir = Path(args.model_dir)
    out_dir = Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    fp16_path = out_dir / f"{args.name}-fp16.gguf"
    q_path = out_dir / f"{args.name}-{args.quant.lower()}.gguf"

    with tempfile.TemporaryDirectory(prefix="of_export_") as tmp_s:
        tmp = Path(tmp_s)
        staged = stage_model_dir(model_dir, tmp)
        run_conversion(staged, fp16_path, tmp)
        if not args.skip_parity:
            check_parity(staged, fp16_path, PARITY_STRINGS)

    run_quantize(fp16_path, q_path, args.quant)
    print(f"wrote {q_path}")


if __name__ == "__main__":
    main()
