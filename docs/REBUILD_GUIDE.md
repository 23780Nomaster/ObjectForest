# 代号：野草（Codename: Wildgrass / ObjectForest）从零重构指南

本文档完整记录了项目从立项到 `v0.3.1`（提交 `c00da42`、`f0b3859` 及 v0.3.1 收尾）的全部 12 个阶段与真实踩坑清单，便于任何开发者独立复现或重构整套离线神经输入法。

---

## Phase 1：立项、目录结构与环境隔离

- **核心目标**：100% 离线、隐私优先、可扩展的中文拼音输入法，基于从零训练的 Qwen3 架构小语言模型，先攻 Linux 原生 IBus，再打包 Android `arm64-v8a` 一体化 APK。
- **仓库结构**：
  - `data/`：词库合并脚本、`lexicon.tsv`（195 万条）、`emoji_pinyin.tsv`（5,484 行）、训练数据合成与预处理。
  - `tokenizer/`：8,192 词表单字 ByteLevel BPE 分词器。
  - `train/`：Qwen3-arch 模型配置、训练脚本（CUDA / MUSA / CPU）、GGUF 导出脚本。
  - `engine/`：C++17 离线推理守护进程（`llama.cpp` + SQLite `UserDict` + 混合排序）。
  - `frontend/ibus/`：Linux 原生 IBus 前端（纯标准库 + PyGObject）。
  - `frontend/android/`：Android Kotlin + XML 一体化 APK（JNI + `sqlite3.c` + 静态 `llama.cpp`）。
- **环境隔离原则**：
  - `.venv/bin/python`（Python 3.12）：ML / 数据 / Tokenizer / 评测。
  - `/usr/bin/python3`（系统 Python + GI）：`frontend/ibus/`。
  - Temurin JDK 17 + Android SDK 34（`build-tools;34.0.0`, `cmake;3.22.1`, `ndk;26.1.10909125`）：`frontend/android/`。

---

## Phase 2：多源词库与表情拼音映射

- 脚本：`data/download_rime_ice.py`
- 合并来源：
  1. `rime-ice` 中文词库（`1,890,483` 条）
  2. `thunlp/THUOCL` 11 领域专业词库（`+12,797` 条）
  3. `rime-ice/en_dicts` 英文与中英混输（`+23,882` 条）
  4. `lisansas/Rime-erciyuan` 二次元/影音（`+5,529` 条）
  5. `Iorest/rime-dict` 补充词库（`+15,141` 条）
- 产出：**`data/lexicon.tsv` = `1,947,832` 条唯一 `(pinyin, word, freq)`**、`data/chars.txt`（`22,997` 字）、`data/emoji_pinyin.tsv`（`5,484` 行，纳入 git）。

---

## Phase 3：自定义 8,192 词表分词器

- 脚本：`tokenizer/build_tokenizer.py`，产物：`artifacts/tokenizer/`
- 词表设计（精确 `vocab_size = 8192`，单字 ByteLevel BPE）：
  - `0..5` 特殊 token：`<|pad|>`, `<|eos|>`, `<|ctx|>`, `<|py|>`, `<|out|>`, `<|unk|>`
  - `6..261` byte fallback
  - `7,582` 常用汉字 + `20` 中文标点各占 1 个 token，保证中文输出无碎片切分。

---

## Phase 4：Qwen3 架构小模型与云端训练

- 配置：`train/model_config.py`（`tiny` 15.74M，`base` 32.39M `Qwen3ForCausalLM`）
- 训练脚本：`train/train.py`（兼容 `cuda`、`musa`/`torch_musa` + `mccl`、`cpu`、`--attn-impl {auto,eager,sdpa}`）
- 实际训练（AutoDL MTT S4000，`bf16 + sdpa`）：
  - 数据量：`1,960,000` 训练 / `40,000` 验证（`BelleGroup/train_2M_CN` + `train_1M_CN`）
  - 步数：`15,000` steps
  - 收敛结果：`val_loss` `9.12` → **`0.1989`**（最佳 **`0.1975`**）
- 本地产物：`artifacts/checkpoint-base/`（权重约 62 MB）。

---

## Phase 5：GGUF 导出与量化

- 脚本：`train/export_gguf.py`
- 关键处理：自定义 8,192 词表哈希不在 `llama.cpp` 的 `convert_hf_to_gguf.py` 内置白名单中，通过内存 monkey-patch 返回 `"qwen2"` pre-tokenizer。
- 校验：Python tokenizer 与 `llama-tokenize` 实现 **11/11 token-ID 严格一致**。
- 导出产物：
  - `artifacts/models/objectforest-base-fp16.gguf`（63 MB）
  - `artifacts/models/objectforest-base-q8_0.gguf`（34 MB，双端默认）

---

## Phase 6：桌面端 C++ 离线引擎 (`engine/`)

- 核心文件：`engine/src/{protocol.hpp,lexicon.hpp,lexicon.cpp,inference.hpp,inference.cpp,main.cpp}`
- 关键机制：
  1. `llama.cpp` CPU 推理 + **KV-cache 前缀复用 + 批处理 Beam Search**。
  2. **防幻觉三道防线**：`count_syllables()` / `approx_syllables()` 音节长度守卫、2–4-gram `has_repetition_loop()` 复读机过滤、`has_unexpected_punct()` 意外标点过滤。
  3. **9 档混合融合排序**：`user_exact (4.5)` > `user_fuzzy (3.6)` > `neural_consensus (3.0)` > `lex_exact+composed (2.2)` > `short_prefix (1.8/0.7)` > `lex_jianpin (1.6/1.1)` > `neural_other (1.2)` > `partial_prefix (1.0, consumed>0)` > `tail_prefix (0.0)`。
  4. **Viterbi 整句拼合**：`compose_sentence()` 处理无空格长全拼。
  5. **跨模式 `UserDict`（SQLite）**：自动迁移 `t9`、`initials`、`pinned` 列；`canonical_pinyin_for()` 归并不同输入模式到标准全拼；支持动态 `half_life_days` 与 `min_count` 防手误门槛，以及 `pin_word()` / `forget_word()`。
  6. **协议扩展**：`Candidate::consumed` 字段支持部分上屏与自造词学习。
- 单元测试：`engine/tests/test_lexicon.cpp`（`260 checks, 0 failures`）。

---

## Phase 7：Linux 原生 IBus 前端 (`frontend/ibus/`)

- 核心文件：`frontend/ibus/{main.py,vu_mode.py,objectforest.xml.in,test_ibus_logic.py}`
- 关键能力：
  - `TOP_K = 50`，`Shift` 单击切中/英，离线 `SurroundingText` 上下文（密码/PIN 严格禁用）。
  - `v` 符号 / 日期 / 数字转大写，`u` 表情搜索。
  - **部分上屏与自造词自动学习**（选中 `consumed > 0` 候选时仅消费前缀音节，整词完成后联合写入 `UserDict`）。
  - 拼音态直接敲中文标点或大写字母自动连同高亮候选词上屏，并补齐 `\` → `、`。
- 单元测试：`frontend/ibus/test_ibus_logic.py`（`83 tests OK`）。

---

## Phase 8：Android `arm64-v8a` 一体化 APK (`frontend/android/`)

- 技术栈：纯 Kotlin + XML（`minSdk 26`, `targetSdk 34`, `arm64-v8a`），零第三方 UI 依赖。
- Native 构建：`frontend/android/app/src/main/cpp/CMakeLists.txt` 静态链接 `llama.cpp` + vendored `sqlite3.c` + `engine/src/{lexicon,inference}.cpp` + `jni_bridge.cpp`。
- 关键系统适配：
  - **16 KB ELF 页对齐**：`-Wl,-z,max-page-size=16384 -Wl,-z,common-page-size=16384`（`readelf -l` 校验 `0x4000`）。
  - **`aapt2` 自动解压兼容**：`ModelAssetManager.kt` 优先读取 `assets/lexicon.tsv`，回退 `lexicon.tsv.gz`。
  - **Android 14+ 权限**：`MainActivity.kt` 用 `imm.enabledInputMethodList` 替代受限的 `Settings.Secure.ENABLED_INPUT_METHODS`。
  - **震动权限**：`AndroidManifest.xml` 声明 `android.permission.VIBRATE`，兼容 API 31+ `VibratorManager` + `FLAG_IGNORE_VIEW_SETTING`。

---

## Phase 9：九键（T9）引擎演进

1. **位置束搜索 DP 替换暴力 DFS**：`kBeamWidth = 24`，复杂度 O(N × beam)，解决 12+ 键超长串耗尽 `budget=3000` 白板的问题；过滤 `m`/`n`/`ng`/`hm`/`hng`/`lo`/`yo` 罕见叹词。
2. **负对数概率打分**：`cached_priors[i] = (logf - 18.0) - 2.0 - extra_pen`，解决正数累加导致 `yi+e+o+hu` 碎切压过 `zheng+ti` 的错误。
3. **跨读音聚合 + 超长整句兜底**：`fuse_t9()` 调用 `lookup_t9()`，未覆盖时回落束搜索 DP + Viterbi `compose()` + 神经模型重排。
4. **左侧常驻竖栏**：空闲时为高频标点列（`，。？！、…；：`）；打字时切换为严格 **单音节 + 首键单字母**。
5. **增量音节锁定（`a45e5a1`）**：输入 `54278` 点 `jia` 后保留 `78` 显示 `jia'78`，左侧继续猜剩余数字，候选词联合查询 `jia'ru`；退格全锁状态先解锁保留数字。
6. **单音节同音字优先**：`n_syl == 1` 且有精确命中时，优先铺开同音单字，不再越翻越长。
7. **9 键 `En` 智能切 26 键英文**：自动记住 9 键偏好，切回 `中` 秒回 9 键。

---

## Phase 10：模块化 UI、全量表情/符号库与四向手势编辑器

- **`KeyboardConfig.kt`**：配置驱动渲染，内置 **6 套预设模板**（`野草青`、`Gboard 暗夜`、`Gboard 浅色`、`苹果/微信`、`搜狗经典`、`OLED 极客`）与 JSON 导出/导入。
- **`MainActivity.kt` 分级菜单**：**`首页 / 外观 / 键位 / 习惯`** 4 个一级 Tab + 可折叠二级卡片 + **实时预览小键盘**。
- **`EmojiCatalog.kt`**：9 大精选分类（`1,245` 个表情）+ `全部`（读取内置 `emoji_pinyin.tsv`，去重 `1,800` 个，每页 `300` 懒加载）。
- **`VUMode.kt`**：`V_STARTER` `14 → 196`，分组 `13 → 18`，共 **`651` 个唯一符号**。
- **四向手势编辑器（`fb8a89f`）**：`SwipeActions`（`up / down / left / right`），可视化点击任意按键编辑，内置 `GesturePresets.geekBindings()`，自动随 JSON 分享。
- **`1 符` 零延迟滑动快选 & 动态 `重输` 键**：6 槽位可自定义；有未上屏内容时 `1 符` / `符` 自动切为 `重输`。

---

## Phase 11：真实踩坑与避坑清单

| # | 问题现象 | 根因 | 解法 |
|---|---------|------|------|
| 1 | 导出 GGUF 报 `get_vocab_base_pre NotImplementedError` | 自定义 8,192 词表哈希不在白名单 | `train/export_gguf.py` 内存 monkey-patch 返回 `"qwen2"` |
| 2 | `base` 模型推理只得 18.3% Top-1 | `llama_vocab_is_control` 拦截 `<|eos|>`；beam search 未重映射 KV `seq_id`；`tokenize_raw` 的 `resize` 覆盖前缀 | 逐一修复 `engine/src/inference.cpp`，`quanpin` Top-5 升至 `100%` |
| 3 | Android NDK 编译 `protocol.hpp` 报错 | NDK `libc++` 删除浮点 `std::from_chars` | 改用 `std::strtod` |
| 4 | Android 启动报找不到 `lexicon.tsv.gz` | `aapt2` 自动解压 `.gz` 为明文 `lexicon.tsv` | `ModelAssetManager.kt` 先读明文再回退 `.gz` |
| 5 | OriginOS 安装弹 16 KB 不兼容警告 | `.so` `LOAD` 段默认 4 KB 对齐 | 链接器加 `-Wl,-z,max-page-size=16384 -Wl,-z,common-page-size=16384` |
| 6 | Android 14+ `MainActivity` 闪退 | `Settings.Secure.ENABLED_INPUT_METHODS` 抛 `SecurityException` | 改用 `imm.enabledInputMethodList` |
| 7 | 震动反馈完全失效 | 缺失 `VIBRATE` 权限 + `KEYBOARD_TAP` 被系统策略忽略 | 加 `VIBRATE` 权限，改走 `VibratorManager` + `FLAG_IGNORE_VIEW_SETTING` |
| 8 | T9 12 键以上候选栏白板 | DFS `budget=3000` 爆掉 + 无 Viterbi 兜底 | 改用位置束搜索 DP (`kBeamWidth=24`) + `lookup()` 兜底 |
| 9 | T9 总蹦出 `yieohu` / `zieohu` 怪切分 | DP 每音节加正数词频，拆得越碎分越高 | 改为标准负对数概率代价 + 单字母元音惩罚 |
| 10 | `1 符` 滑动弹窗总从最右端开始闪 | 弹窗首帧子 View 未 layout，`getLocationOnScreen` 返回 `[0,0]` | 用实测 `punctPopupWidth` 和锚点坐标直接算索引 |
| 11 | `zhengtis` 蹦出「真会是」 | `UserDict` 仅等号查询；半音节 `count_syllables==0` 失效 | `UserDict` 增加 `t9`/`initials`；`approx_syllables()` + 半音节短前缀提权 |

---

## Phase 12：v0.3 输入舒适度升级与收尾（搜狗式体验）

- **引擎层（`c00da42`、`f0b3859`）**：11 组模糊音（`FuzzyFlag` + `set_fuzzy` 协议）、26 键邻键/换位错拼纠正、`UserDict` 负反馈与 bigram 记忆、日期/时间与四则运算跟随候选、`PunctuationHabit`、神经推理慢查询熔断；保留局部上屏 `consumed`（`jiuzheyang` → `就`）并为 442 个超高频单字加 `1.5×` 提权。
- **双端接线**：Android 新增「习惯 · 模糊音」卡片（`KeyboardConfig.fuzzyFlags` 随 JSON 持久化）并在配置加载/引擎就绪时调用 `EngineBridge.setFuzzyFlags`；Android + IBus 在提交词语后 5 秒内空缓冲退格上报 `negative`；Android 端在句末提交 `。` / `！` / `？` 时记录 `PunctuationHabit` 的 `add`，随即退格删除时记录 `remove`。
- **工程收尾**：`engine/src/jni_bridge.cpp` 改为仅在 `__ANDROID__` 下转发 `frontend/android/app/src/main/cpp/jni_bridge.cpp`（单一真源）；`frontend/android/app/.cxx/` 取消跟踪并加入 `.gitignore`；`build_apk.sh` 自动发现 `$HOME/.local/jdk/jdk-17*`；IBus 元数据升级至 `0.3.1` / `草`。

---

## 复现命令速查（Quickstart Checklist）

```bash
# 桌面 C++ 引擎
cmake -B engine/build -S engine -DCMAKE_BUILD_TYPE=Release
cmake --build engine/build -j
ctest --test-dir engine/build --output-on-failure

# Linux IBus 前端单测
/usr/bin/python3 frontend/ibus/test_ibus_logic.py

# Android ARM64 一体化 APK
JAVA_HOME=/path/to/jdk17 ANDROID_HOME=/path/to/android-sdk bash frontend/android/build_apk.sh
adb install -r frontend/android/app/build/outputs/apk/debug/app-debug.apk
```
