# 代号：野草 / Codename: Wildgrass

> **原项目名 / Repository Slug**: `ObjectForest` · **协议 / License**: `MITNC-1.1` (MIT + No Capture License)

一个 **100% 离线**、基于从零训练的 **Qwen3 架构小语言模型（32.39M）** 构建的中文拼音输入法，同时覆盖 **Linux 原生 IBus** 与 **Android `arm64-v8a` 一体化 APK**。

A **100% offline** Chinese Pinyin IME powered by a from-scratch **Qwen3-architecture small language model (32.39M)**, targeting both **Linux (native IBus)** and **Android (`arm64-v8a` all-in-one APK)**.

---

## 为什么叫「野草」？ / Why "Wildgrass"?

输入法不应是盘踞云端、窃取草稿、强推广告的黑盒巨兽。它应当像**野草**一样：

- **高适应性 / High Adaptability**：同一套离线核心适配桌面 26 键与手机 9/26 键；外观、材质、圆角、数字行、工具栏插槽、甚至**每个按键的上下左右四向滑动手势**都可由你自由拼接。
- **分布性 / Distributed**：模型量化后仅 `34 MB`（`Q8_0`），每台设备独立运行完整推理与本地词库，无单点依赖、无网络延迟。
- **去中心性 / Decentralized**：**绝不联网、绝不上报任何输入框文本**；学习词典完全存储在你自己的本地 SQLite 数据库中，记忆时长、防手误门槛、置顶与遗忘均由你掌控。

---

## 核心特性 / Key Features

- **从零训练 Qwen3 小模型**：`base` 版本 `32.39M` 参数，在 `1.96M` 中文训练语料上训练 `15,000` 步，`val_loss` 从 `9.12` 收敛至 **`0.1989`**（最佳 **`0.1975`**）。
- **195 万多源融合词库**：合并 `rime-ice`、`THUOCL` 11 领域、`en_dicts` 中英、`Rime-erciyuan`、`Iorest/rime-dict`，共 **`1,947,832`** 条词条 + `5,484` 行表情拼音映射。
- **跨模式本地学习 & 记忆调控**：
  - 9 键、26 键前缀与简拼上屏自动归并到标准全拼（SQLite `t9` / `initials` / `pinned`）。
  - 支持配置记忆半衰期（`3天 / 7天 / 30天 / 90天 / 1年`）与防手误门槛（`1 / 2 / 3 次`），长按候选词支持 **`★ 置顶`** 或 **`忘掉`**。
- **成熟输入体验**：
  - 9 档混合排序 + 离线 `SurroundingText` 上下文重排（密码/PIN 输入框严格禁用上下文）。
  - **简拼（Jianpin）**（`wsm` → `为什么`、`zts` → `整体上`）、**隔音符 `'` 分词**（`xi'an` → `西安`）。
  - **逐级退回 & 部分上屏 + 自造词自动学习**（如 `jiaonan` 下选 `交` 保留 `nan`，拼完 `男` 自动记入 `交男`）。
  - 单音节查询优先展示全量同音字；`v` 符号模式（**651 个符号**）/ `u` 表情搜索。
- **九键（T9）深度重构**：
  - 位置束搜索 DP（负对数概率，`kBeamWidth=24`），长句不卡顿不白板。
  - **左侧常驻竖栏**：空闲时为高频标点快捷列（`，。？！、…；：`），打字时严格只显示 **单音节 + 首键单字母**。
  - **增量音节锁定**：输入 `54278` 点 `jia` 后保留 `78` 显示 `jia'78`，继续猜剩余音节。
  - **全数字键上滑输入数字**、**`1 符` 零延迟滑动快选进阶标点（6 槽位可自定义）**、**动态「重输」键**、**9 键 `En` 智能切 26 键英文**。
- **Android 模块化外观与手势定制**：
  - 简洁的 **4 Tab 一级菜单 + 可折叠二级卡片**（`首页 / 外观 / 键位 / 习惯`）。
  - 内置 **6 套预设模板**（`野草青`、`Gboard 暗夜`、`Gboard 浅色`、`苹果/微信`、`搜狗经典`、`OLED 极客`）与 **实时预览小键盘**。
  - **可视化单键四向滑动编辑器**：`9 键` / `26 键` 任意键可独立绑定 `↑ / ↓ / ← / →` 动作或任意文本，内置 **`极客四向预设`**，支持 **JSON 一键导出/导入**。
  - **全量表情面板**（长按 `🌐` 呼出）：9 大精选分类（`1,245` 个）+ `全部`（`1,800` 个去重表情，懒加载），支持点 `🔍 搜索` 临时呼出键盘搜索表情。
- **v0.3.x 输入舒适度升级**：11 组可配置模糊音（Android「习惯」Tab 开关）、26 键邻键/换位错拼纠正、退格自动负反馈（Android + IBus）、用户 bigram 联想、标点习惯学习、日期/时间与四则运算跟随候选、神经推理慢查询熔断。
  *v0.3.x typing-comfort upgrades: 11 toggleable fuzzy-pinyin pairs, QWERTY typo/transposition correction, automatic backspace negative feedback (Android + IBus), user bigram suggestions, punctuation-habit learning, date/calculator follower candidates, and a slow-query neural circuit breaker.*

---

## 下载与快速开始 / Download & Quick Start

### Android (`arm64-v8a` 一体化 APK)
- **最新开箱即用安装包**：前往 [Releases `v0.2.0`](https://github.com/23780Nomaster/ObjectForest/releases/tag/v0.2.0) 下载 **`ObjectForest-v0.2.0-arm64.apk`**（约 `68.1 MB`，已内置 `Q8_0` 模型 + 195 万词库 + 1,800 去重表情，满足 16 KB ELF 页对齐）。
- 模型 / 词库 / Tokenizer 独立文件见 [Releases `v0.1.0`](https://github.com/23780Nomaster/ObjectForest/releases/tag/v0.1.0)。
- 注：当前发布包为 debug 签名，部分系统（如 OriginOS）首次安装会提示一次“可调试应用”，点击确认即可正常使用。

### Linux (Fedora / GNOME Wayland IBus)
```bash
# 1. 编译 C++ 推理引擎并运行单测
cmake -B engine/build -S engine -DCMAKE_BUILD_TYPE=Release
cmake --build engine/build -j
ctest --test-dir engine/build --output-on-failure

# 2. 启动守护进程并注册 IBus 引擎
./engine/build/objectforest-daemon \
  --model artifacts/models/objectforest-base-q8_0.gguf \
  --lexicon data/lexicon.tsv
```
（完整从零复现步骤见下方重构文档。）

---

## 版本更新记录 / Version History

详细记录见 [CHANGELOG.md](CHANGELOG.md)。

### v0.3.1（含 `c00da42`、`f0b3859` 及本次收尾）
- 局部上屏 `consumed` 保留（`jiuzheyang` → `就`）、442 个超高频单字 `1.5×` 提权。
- Android「习惯」Tab 新增 11 组模糊音开关（随 JSON 配置持久化），配置加载/引擎就绪时同步 `EngineBridge.setFuzzyFlags`。
- Android + IBus 自动退格负反馈（提交后 5 秒内退格上报 `negative`）；Android `PunctuationHabit` 记录 `add` / `remove`。
- 工程收尾：`jni_bridge.cpp` 单一真源、`.cxx/` 取消跟踪、`build_apk.sh` 自动发现 JDK 17、IBus 元数据升级至 `0.3.1` / `草`。

### v0.2.0（含 `2627bca`、`fb8a89f`、`a45e5a1` 及本次分级菜单与更名）
- 跨模式 `UserDict` 学习（`t9` / `initials` / `pinned`）、记忆时长（半衰期）与防手误门槛、长按候选词 `★ 置顶` / `忘掉`。
- 9 档混合排序、`approx_syllables()`、简拼主链路、隔音符 `'` 精确分词、部分上屏与自造词学习、单音节同音字优先。
- 九键位置束搜索 DP、负对数概率打分、左侧常驻标点/单音节竖栏、增量音节锁定（`a45e5a1`）、动态 `重输` 键、全数字键上滑数字、`1 符` 零延迟滑动快选（6 槽位可自定义）、9 键 `En` 智能切 26 键。
- 模块化皮肤系统（6 套预设 + 实时预览 + JSON 导入/导出）、**`首页/外观/键位/习惯` 4 Tab 分级菜单**、**可视化四向手势编辑器**（`fb8a89f`）。
- 全量表情面板（`1,245` 精选 + `1,800` TSV 懒加载）与 `v` 模式全量符号库（`651` 个唯一符号）；移除多余的 `u 表情` 按钮；修复 `VIBRATE` 权限导致的震动失效。
- 品牌显示名称全面更新为 **「代号：野草 / Codename: Wildgrass」**。

### v0.1.0
- 首个公开版本：Qwen3 架构小模型（`base` 32.39M）云端训练与 `Q8_0` GGUF 量化导出。
- 1,947,832 条多源词库 + `v`/`u` 模式 + Linux 原生 IBus 前端 + Android `arm64-v8a` APK（16 KB ELF 页对齐）。
- 协议切换为 `MITNC-1.1`。

---

## 从零重构指南 / Rebuild From Scratch

从立项、数据构建、分词器、云端训练、GGUF 导出、C++ 推理引擎、双端前端、T9 演进到**全部踩坑与避坑清单**，均已按阶段整理在独立文档中，任何开发者都可以照着从 0 重构出完整项目：

👉 **[docs/REBUILD_GUIDE.md](docs/REBUILD_GUIDE.md)**

---

## 协议 / License

本项目采用 **[MITNC-1.1 (MIT + No Capture License)](LICENSE)**。
