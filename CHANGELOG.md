# 更新日志 (Changelog) — 代号：野草 (Codename: Wildgrass / ObjectForest)

所有面向用户的重大变更都会记录在此文件中。

## [0.3.1] - 2026-12-31

### 局部上屏修复与超高频单字提权
- **局部上屏 `consumed` 保留**：修复九键锁定/去重后候选 `consumed` 被清零的问题，`jiuzheyang` 等输入选 `就` 后可继续输入剩余音节。
- **442 个超高频单字 `1.5×` 提权**：单字首选更贴近日常输入习惯。

### 输入舒适度双端接线
- **Android 模糊音开关**：`KeyboardConfig.fuzzyFlags` 随配置 JSON 导入/导出；「习惯」Tab 新增「模糊音」卡片，覆盖 11 组常见模糊音（对应 `engine/src/lexicon.hpp` 的 `FuzzyFlag` 位），配置加载与引擎就绪时调用 `EngineBridge.setFuzzyFlags`。
- **自动退格负反馈**：Android 与 IBus 均在提交词语后 5 秒内检测空缓冲退格并上报 `negative`（Android 走 `EngineBridge.recordNegative`，IBus 发送 `{"op":"negative"}`，守护进程不支持时静默忽略）。
- **`PunctuationHabit` 接线**：Android 端在句末提交 `。` / `！` / `？` 时按应用记录 `add`，紧随其后立即退格删除时记录 `remove`。
- **IBus 元数据更新**：组件版本 `0.3.1`，图标字 `草`。

### 工程收尾
- **`jni_bridge.cpp` 单一真源**：`engine/src/jni_bridge.cpp` 仅在 `__ANDROID__` 下转发包含 `frontend/android/app/src/main/cpp/jni_bridge.cpp`，桌面构建为空翻译单元。
- **取消跟踪 `.cxx/` 构建缓存**：`frontend/android/app/.cxx` 已从版本库移除并加入 `.gitignore`。
- **`build_apk.sh` JDK 17 自动发现**：新增 `$HOME/.local/jdk/jdk-17*` 候选路径。

## [0.3.0] - 2026-12-31

### 输入舒适度引擎升级（桌面端 & Android 同步）
- **模糊音**：新增 11 组可配置模糊音标志（`z/zh`、`c/ch`、`s/sh`、`l/n`、`f/h`、`r/l`、`an/ang`、`en/eng`、`in/ing`、`ian/iang`、`uan/uang`），扩展变体轻罚（`0.85`）保证精确命中优先。
- **26 键错拼纠正**：新增基于 QWERTY 邻键与相邻换位（transposition）的纠错查询，仅接受精确匹配结果，减少误纠。
- **负反馈与用户 bigram 记忆**：`UserDict` 新增 `record_negative`（退格/撤销降权）与 `record_bigram`（前词 → 后词联想）。
- **智能跟随候选**：新增日期/时间快捷输入与安全四则运算计算器候选（`match_followers`）。
- **标点习惯学习（`PunctuationHabit`）**：按 `(app_id, punct_type)` 维护滑动窗口；「去掉」始终优先于「添加」，高置信度「去掉」习惯可关闭自动标点。
- **神经推理熔断**：慢查询超时后进入 4 次查询冷却，自动跳过模型推理，避免持续卡顿。
- **协议与 JNI 同步**：桌面 daemon 新增 `negative` / `set_fuzzy` 操作与提交上下文；Android JNI 与 `EngineBridge.kt` 补齐 `nativeRecordNegative`、`nativeSetFuzzyFlags`、`nativeRecordPuncAction`、`nativeShouldAutoPunct` 绑定。

## [0.2.0] - 2026-12-27

### 核心引擎与学习能力（桌面端 & Android 同步）
- **跨模式用户词典学习（`UserDict`）**：
  - 自动迁移新增 `t9`、`initials` 与 `pinned` 列（兼容并自动回填历史词库）。
  - 无论通过 9 键、26 键前缀还是简拼上屏的词语，均通过 `canonical_pinyin_for()` 统一归并到标准全拼。
  - 新增 `query_smart()`（精确 `4.5` > 前缀/简拼 `3.6`）与 `query_t9()`（精确 `4.5` > 九键前缀 `3.6`）。
- **记忆时长与防手误门槛**：
  - 支持配置半衰期（`3天 / 7天 / 30天 / 90天 / 1年`）与最小入库次数（`1 / 2 / 3 次`）。
  - 长按任意候选词支持主动 **「★ 置顶」**（免疫衰减与次数门槛，永久最高权重）或 **「忘掉」**（从词典彻底移除）。
- **成熟 9 档混合排序与逐级退回**：
  - 新增 `approx_syllables()`（识别半音节尾辅音，如 `zhengtis` → 3 音节），解决半音节时未验证模型猜测压过高频前缀词（`整体上`）的问题。
  - 新增 `lookup_partial_prefixes()` / `lookup_t9_partial_prefixes()`，并支持 **部分上屏（Partial Commit）与自造词自动学习**（如在 `jiaonan` 下选 `交` 保留 `nan`，拼完 `男` 自动记入 `交男`）。
  - **单音节同音字优先**：单音节查询有精确命中时，优先铺开同音单字，避免展开菜单越翻越长。
  - 真正接入 **简拼（Jianpin）** 主链路（`wsm` → `为什么`、`zts` → `整体上`），并仅在非完整全拼时触发。
  - 支持 **隔音符 `'` 精确分词**（`xi'an` → `西安`，过滤单字 `先`）。

### 九键（T9）引擎与交互重构（Android）
- **位置束搜索 DP 替换暴力 DFS**：复杂度降至 O(N × beam)，彻底解决 12+ 键超长输入耗尽预算白板的问题；过滤 `m`/`n`/`ng`/`hm`/`hng`/`lo`/`yo` 罕见叹词污染。
- **负对数概率 Viterbi 打分**：修正正数累加导致碎切（`yieohu` / `zieohu`）压过整词（`zhengti`）的符号错误。
- **左侧常驻竖栏**：默认切换为左侧竖栏；无输入内容时常驻高频标点快捷列（`，。？！、…；：`），打字时严格只显示 **单音节切分 + 首键单字母**（绝不出现多音节长串）。
- **动态「重输」键**：有未上屏内容时，`1 符` / `符` 自动高亮切换为 `重输`，一键清空全部未上屏内容。
- **全数字键上滑输入数字**（`1`、`2–9`、`0`），以及 **`1 符` 零延迟滑动快选**（向右/斜向一拉即弹出并高亮，松手即上屏；6 个槽位可在 App 内自由替换并支持自定义文本）。
- **9 键 `En` 智能切 26 键英文**：点 `中/En` 自动切到 26 键打英语，点回 `中` 自动记住偏好切回 9 键。

### Android 模块化外观定制与表情/符号库
- 新增 [KeyboardConfig.kt](frontend/android/app/src/main/java/com/objectforest/ime/KeyboardConfig.kt)：配置驱动动态渲染引擎，内置 **6 套预设模板**（森林青、Gboard 暗夜、Gboard 浅色、苹果/微信、搜狗经典、OLED 极客）。
- [MainActivity.kt](frontend/android/app/src/main/java/com/objectforest/ime/MainActivity.kt) 内置 **实时预览小键盘** 与 **5 大模块调节面板**（风格/圆角/高度/间距/字号/展开列数/九键拼音条位置/26键数字行/工具栏插槽/按键气泡/声音/震动/记忆策略/1键符号槽位），支持 **JSON 导出/导入**。
- **全量表情面板**（新增 [EmojiCatalog.kt](frontend/android/app/src/main/java/com/objectforest/ime/EmojiCatalog.kt)）：长按 `🌐` 打开全屏表情面板，含 **9 大精选分类（1,245 个表情）** + **`全部`（1,800 个去重表情，源自 5,484 条 TSV，分页懒加载）**，支持点 `🔍 搜索` 临时呼出当前键盘搜索表情。
- **全量 `v` 符号库**（[VUMode.kt](frontend/android/app/src/main/java/com/objectforest/ime/VUMode.kt)）：启动常用符号 `14 → 196`，分组 `13 → 18`，共 **651 个唯一符号**（标点、括号引号、箭头、数学、完整圈号/罗马数字、货币单位、希腊字母、几何图形、特殊符号）。
- 移除符号面板底部多余的 `u 表情` 按钮，平衡底行宽度。
- 修复缺失 `VIBRATE` 权限导致的震动反馈失效问题（兼容 API 31+ `VibratorManager`）。
- 桌面端 IBus 新增拼音态直接输入中文标点/大写字母自动上屏候选词，并补齐 `\` → `、`。

## [0.1.0] - 2026-12-26
- 首个公开版本：Qwen3 架构小模型（`base` 32.39M）云端训练与 `Q8_0` GGUF 量化导出。
- 1,947,832 条多源中文/专业/英文/二次元/影音词库 + `v`/`u` 模式。
- Linux 原生 IBus 前端与 Android `arm64-v8a` 一体化 APK（16 KB ELF 页对齐）。
- 切换协议至 `MITNC-1.1`。
