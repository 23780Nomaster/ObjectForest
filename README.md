# ObjectForest — 离线神经中文拼音输入法

ObjectForest 是一个 **100% 离线、隐私优先** 的 Linux 中文拼音输入法（IME）。
核心是一个从零训练的微型语言模型（HuggingFace `Qwen3ForCausalLM` 架构，约 16–32M 参数），
通过 C++ 推理守护进程 + 原生 IBus 前端在 Fedora GNOME 上提供毫秒级、带上下文理解的中文候选。

**特性**：全拼 / 简拼 / 混合输入、长上下文消歧（最多 64 字上文）、QWERTY 错键容错、中英混输、
单字符 Tokenizer（8192 词表，每个按键 100% 复用 KV Cache）。

## 架构

```
┌──────────────────────────┐   AF_UNIX socket    ┌──────────────────────────────┐
│  frontend/ibus/main.py   │   (行分隔 JSON)      │  engine/build/               │
│  IBus.Engine 前端         │◄──────────────────►│  objectforest-daemon (C++17) │
│  · IMEState 状态机        │  ping/query/commit/ │  · llama.cpp KV-Cache 前缀复用 │
│  · DaemonClient 自动拉起   │  reset             │  · Beam Search 解码           │
│  · 候选栏 / 预编辑渲染      │                     │  · 词库 Trie + SQLite 用户词典 │
└──────────────────────────┘                     └──────────────────────────────┘
```

## 目录结构

```
├── docs/SPEC.md          # 权威技术规范（先读它）
├── tokenizer/            # 8192 词表单字 ByteLevel BPE
├── data/                 # rime-ice 词库解析、拼音语料合成、memmap 分片
├── train/                # Qwen3ForCausalLM 配置、训练循环、GGUF 导出
│   └── cloud/            # AutoDL / RTX 4090 云端训练脚本
├── engine/               # C++17 推理守护进程（llama.cpp + Trie + SQLite）
├── frontend/ibus/        # 原生 IBus 前端（纯 stdlib + GI，零 pip 依赖）
├── bench/                # 评测用例与端到端基准测试
└── artifacts/            # 生成的 tokenizer / 检查点 / GGUF 模型（已 gitignore）
```

## 在 Fedora GNOME 上启用

```bash
# 1. 构建 C++ 守护进程（依赖 cmake/ninja/g++/sqlite3，llama.cpp 需先构建）
cmake -S engine -B engine/build && cmake --build engine/build

# 2. 安装 IBus 组件（渲染 XML 到 /usr/share/ibus/component/ 并刷新缓存）
bash frontend/ibus/install.sh            # 需要 root（自动 sudo）
bash frontend/ibus/install.sh --dry-run  # 无需 root 预览

# 3. 重启 IBus 后在「设置 → 键盘 → 输入源」中添加「中文 → ObjectForest」
ibus restart
```

模型文件放在 `artifacts/models/objectforest-smoke-q8_0.gguf`（或 `objectforest-q8_0.gguf`），
前端在打字时若发现守护进程未运行会自动拉起（无模型时自动降级为词库模式）。

常用按键：`a-z`/`'` 组拼音 · `空格` 上屏首选 · `1-5` 选候选 · `-`/`=`/`PgUp`/`PgDn` 翻页 ·
`↑`/`↓` 移动高亮 · `回车` 上屏原始拼音 · `Esc` 取消 · 单击 `Shift` 切换中英文 · 中文标点自动转换（含智能引号）。

## 云端 GPU 训练（AutoDL / RTX 4090）

```bash
# 云端：安装依赖并启动 DDP bf16 训练 + GGUF 导出
bash train/cloud/setup_cloud.sh          # 支持 HF_ENDPOINT=https://hf-mirror.com
bash train/cloud/train_cloud.sh          # 产出 artifacts/checkpoint-base/ 与 .gguf

# 本地：把训练好的 .gguf 放到模型目录即可被前端自动加载
scp cloud:/path/to/objectforest-q8_0.gguf artifacts/models/
```

## 基准测试与单元测试

```bash
# 前端逻辑单元测试（系统 python3，无需 IBus 守护进程）
/usr/bin/python3 frontend/ibus/test_ibus_logic.py

# 端到端基准：先启动守护进程，再跑 bench/eval_cases.jsonl（131 条用例）
engine/build/objectforest-daemon --model artifacts/models/objectforest-q8_0.gguf \
    --lexicon data/lexicon.tsv &
.venv/bin/python bench/run_bench.py --output bench/result.json

# 其余模块（Python 3.12 venv）
.venv/bin/pytest tokenizer/ data/ train/
```

## 许可证

MIT + No Capture License (MITNC-1.1 / `LicenseRef-MITNC-1.1`) — 见 [LICENSE](LICENSE)。Source-Available License (Not OSI Open Source). 第三方依赖（llama.cpp、rime-ice、THUOCL 等）遵循其各自许可证。
