package com.objectforest.ime

import android.app.Activity
import android.app.AlertDialog
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.content.Intent
import android.graphics.Color
import android.graphics.drawable.GradientDrawable
import android.os.Bundle
import android.provider.Settings
import android.view.Gravity
import android.view.View
import android.view.inputmethod.InputMethodManager
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.ScrollView
import android.widget.SeekBar
import android.widget.Switch
import android.widget.TextView
import android.widget.Toast

class MainActivity : Activity() {

    private lateinit var tvImeState: TextView
    private lateinit var progressEngine: ProgressBar
    private lateinit var tvEngineStatus: TextView
    private lateinit var mainScroll: ScrollView
    private lateinit var tabBar: LinearLayout
    private lateinit var previewContainer: LinearLayout
    private lateinit var previewContainerLayout: LinearLayout
    private lateinit var presetBar: LinearLayout
    private lateinit var contMaterial: LinearLayout
    private lateinit var contSize: LinearLayout
    private lateinit var contLayout: LinearLayout
    private lateinit var contGesture: LinearLayout
    private lateinit var contFeedback: LinearLayout
    private lateinit var contMemory: LinearLayout
    private lateinit var contFuzzy: LinearLayout
    private val tabLabels = mutableListOf<TextView>()
    private val tabIndicators = mutableListOf<View>()
    private var panels: List<View> = emptyList()

    private var currentConfig: KeyboardConfig = KeyboardPresets.gboardDark

    private val assetListener: (EngineStatus) -> Unit = { status ->
        progressEngine.progress = status.progress
        tvEngineStatus.text = status.message
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_main)
        tvImeState = findViewById(R.id.tvImeState)
        progressEngine = findViewById(R.id.progressEngine)
        tvEngineStatus = findViewById(R.id.tvEngineStatus)
        mainScroll = findViewById(R.id.mainScroll)
        tabBar = findViewById(R.id.tabBar)
        previewContainer = findViewById(R.id.previewContainer)
        previewContainerLayout = findViewById(R.id.previewContainerLayout)
        presetBar = findViewById(R.id.presetBar)
        contMaterial = findViewById(R.id.contMaterial)
        contSize = findViewById(R.id.contSize)
        contLayout = findViewById(R.id.contLayout)
        contGesture = findViewById(R.id.contGesture)
        contFeedback = findViewById(R.id.contFeedback)
        contMemory = findViewById(R.id.contMemory)
        contFuzzy = findViewById(R.id.contFuzzy)
        panels = listOf(
            findViewById(R.id.panelHome),
            findViewById(R.id.panelAppearance),
            findViewById(R.id.panelLayout),
            findViewById(R.id.panelBehavior)
        )
        setupTabs()
        setupCollapsibleCards()

        findViewById<View>(R.id.btnEnable).setOnClickListener {
            try {
                startActivity(Intent(Settings.ACTION_INPUT_METHOD_SETTINGS))
            } catch (_: Throwable) {
                startActivity(Intent(Settings.ACTION_SETTINGS))
            }
        }
        findViewById<View>(R.id.btnSwitch).setOnClickListener {
            val imm = getSystemService(Context.INPUT_METHOD_SERVICE) as? InputMethodManager
            imm?.showInputMethodPicker()
        }
        findViewById<View>(R.id.btnExportJson).setOnClickListener { showExportDialog() }
        findViewById<View>(R.id.btnImportJson).setOnClickListener { showImportDialog() }
        findViewById<View>(R.id.btnResetConfig).setOnClickListener {
            updateConfig(KeyboardPresets.gboardDark)
            rebuildConfigControls()
            toast("已恢复默认模板")
        }

        currentConfig = KeyboardConfigStore.load(this)
        renderPresets()
        renderPreview()
        rebuildConfigControls()
    }

    override fun onStart() {
        super.onStart()
        refreshImeState()
        ModelAssetManager.addListener(this, assetListener)
    }

    override fun onResume() {
        super.onResume()
        refreshImeState()
    }

    override fun onStop() {
        super.onStop()
        ModelAssetManager.removeListener(assetListener)
    }

    // ---- 4-tab navigation & collapsible cards -------------------------------

    private fun setupTabs() {
        val d = resources.displayMetrics.density
        val labels = listOf("首页", "外观", "键位", "习惯")
        for ((i, label) in labels.withIndex()) {
            val tab = LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                gravity = Gravity.CENTER
                setPadding(0, dp(8), 0, 0)
                isClickable = true
                layoutParams = LinearLayout.LayoutParams(
                    0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f
                )
            }
            tab.addView(
                TextView(this).apply {
                    text = label
                    textSize = 14f
                    gravity = Gravity.CENTER
                    setTextColor(getColor(R.color.text_secondary))
                }
            )
            tab.addView(
                View(this).apply {
                    background = GradientDrawable().apply {
                        shape = GradientDrawable.RECTANGLE
                        cornerRadius = 2f * d
                        setColor(getColor(R.color.accent))
                    }
                    layoutParams = LinearLayout.LayoutParams(dp(28), dp(3)).apply {
                        topMargin = dp(6)
                    }
                }
            )
            tab.setOnClickListener { selectTab(i) }
            tabBar.addView(tab)
            tabLabels.add(tab.getChildAt(0) as TextView)
            tabIndicators.add(tab.getChildAt(1))
        }
        selectTab(0)
    }

    private fun selectTab(index: Int) {
        panels.forEachIndexed { i, panel ->
            panel.visibility = if (i == index) View.VISIBLE else View.GONE
        }
        tabLabels.forEachIndexed { i, label ->
            label.setTextColor(
                getColor(if (i == index) R.color.accent else R.color.text_secondary)
            )
        }
        tabIndicators.forEachIndexed { i, indicator ->
            indicator.visibility = if (i == index) View.VISIBLE else View.INVISIBLE
        }
        mainScroll.scrollTo(0, 0)
    }

    private fun setupCollapsibleCards() {
        val pairs = listOf(
            R.id.hdrMaterial to R.id.contMaterial,
            R.id.hdrSize to R.id.contSize,
            R.id.hdrLayout to R.id.contLayout,
            R.id.hdrGesture to R.id.contGesture,
            R.id.hdrFeedback to R.id.contFeedback,
            R.id.hdrMemory to R.id.contMemory,
            R.id.hdrFuzzy to R.id.contFuzzy,
            R.id.hdrBackup to R.id.contBackup
        )
        for ((headerId, contentId) in pairs) {
            val header = findViewById<TextView>(headerId)
            val content = findViewById<View>(contentId)
            val title = header.text.toString().removePrefix("▾ ").trim()
            header.setOnClickListener {
                val collapse = content.visibility == View.VISIBLE
                content.visibility = if (collapse) View.GONE else View.VISIBLE
                header.text = (if (collapse) "▸ " else "▾ ") + title
            }
        }
    }

    private fun refreshImeState() {
        val enabled = isOurImeEnabled()
        val selected = isOurImeSelected()
        tvImeState.text = when {
            selected -> "状态：已启用，并设为当前输入法"
            enabled -> "状态：已启用，请点击“切换输入法”选择 代号：野草"
            else -> "状态：未启用，请先点击“启用输入法”"
        }
    }

    private fun isOurImeEnabled(): Boolean {
        val imm = getSystemService(Context.INPUT_METHOD_SERVICE) as? InputMethodManager
            ?: return false
        return runCatching {
            imm.enabledInputMethodList.any { it.packageName == packageName }
        }.getOrDefault(false)
    }

    private fun isOurImeSelected(): Boolean {
        return runCatching {
            val current = Settings.Secure.getString(
                contentResolver, Settings.Secure.DEFAULT_INPUT_METHOD
            )
            current != null && current.startsWith(IME_ID_PREFIX)
        }.getOrDefault(false)
    }

    // ---- Customization studio ---------------------------------------------

    private fun updateConfig(newCfg: KeyboardConfig, markCustom: Boolean = false) {
        currentConfig = if (markCustom) newCfg.copy(presetId = "custom") else newCfg
        KeyboardConfigStore.save(this, currentConfig)
        renderPresets()
        renderPreview()
    }

    private fun renderPresets() {
        val d = resources.displayMetrics.density
        presetBar.removeAllViews()
        for (preset in KeyboardPresets.all) {
            val active = currentConfig.presetId == preset.id
            val card = LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                setPadding(dp(12), dp(10), dp(12), dp(10))
                background = GradientDrawable().apply {
                    shape = GradientDrawable.RECTANGLE
                    cornerRadius = 10f * d
                    setColor(preset.config.bgColor)
                    setStroke(
                        if (active) maxOf(2, dp(2)) else maxOf(1, dp(1)),
                        if (active) preset.config.accentColor else preset.config.borderColor
                    )
                }
                setOnClickListener {
                    updateConfig(preset.config)
                    rebuildConfigControls()
                }
            }

            // Tiny color swatch row
            val swatches = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
            for (c in listOf(preset.config.keyColor, preset.config.keySpecialColor, preset.config.accentColor)) {
                val dot = View(this).apply {
                    background = GradientDrawable().apply {
                        shape = GradientDrawable.OVAL
                        setColor(c)
                    }
                }
                swatches.addView(
                    dot,
                    LinearLayout.LayoutParams(dp(10), dp(10)).apply { setMargins(0, 0, dp(4), 0) }
                )
            }
            card.addView(swatches)

            card.addView(
                TextView(this).apply {
                    text = preset.name
                    textSize = 13f
                    setTextColor(preset.config.textPrimary)
                    setPadding(0, dp(6), 0, 0)
                }
            )
            card.addView(
                TextView(this).apply {
                    text = preset.subtitle
                    textSize = 10f
                    setTextColor(preset.config.textSecondary)
                }
            )

            presetBar.addView(
                card,
                LinearLayout.LayoutParams(dp(108), LinearLayout.LayoutParams.WRAP_CONTENT).apply {
                    setMargins(0, 0, dp(8), 0)
                }
            )
        }
    }

    private fun renderPreview() {
        renderPreviewInto(previewContainer)
        renderPreviewInto(previewContainerLayout)
    }

    private fun renderPreviewInto(container: LinearLayout) {
        val cfg = currentConfig
        val d = resources.displayMetrics.density
        container.removeAllViews()
        container.background = GradientDrawable().apply {
            shape = GradientDrawable.RECTANGLE
            cornerRadius = 12f * d
            setColor(cfg.bgColor)
            setStroke(maxOf(1, dp(1)), getColor(R.color.panel_stroke))
        }

        // Toolbar + candidate preview row
        val tbRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(2), dp(2), dp(2), dp(4))
        }
        val tbStroke = if (cfg.keyStyle == KeyboardConfig.STYLE_OUTLINED) cfg.borderColor else null
        if (cfg.showLayoutBtn) {
            tbRow.addView(previewPill(d, cfg, "9键", cfg.keySpecialColor, cfg.textSecondary, tbStroke))
        }
        if (cfg.showVuButtons) {
            tbRow.addView(previewPill(d, cfg, "v", cfg.keySpecialColor, cfg.textSecondary, tbStroke))
            tbRow.addView(previewPill(d, cfg, "u", cfg.keySpecialColor, cfg.textSecondary, tbStroke))
        }
        tbRow.addView(
            previewPill(
                d, cfg, "野草", cfg.candPrimaryBgColor, cfg.textPrimary,
                if (cfg.keyStyle == KeyboardConfig.STYLE_OUTLINED) cfg.accentColor else null
            )
        )
        tbRow.addView(previewPill(d, cfg, "输入法", cfg.candBgColor, cfg.textSecondary, null))
        tbRow.addView(previewPill(d, cfg, "模板", cfg.candBgColor, cfg.textSecondary, null))
        container.addView(tbRow)

        val gap = dp(cfg.keyGapDp)
        if (cfg.showNumberRow) {
            val numRow = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
            for (digit in "1234567890") {
                numRow.addView(
                    previewKey(d, cfg, digit.toString(), cfg.keyColor, cfg.textPrimary, 10f, gap)
                )
            }
            container.addView(
                numRow,
                LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, dp(22))
            )
        }

        val sampleRows = listOf("qwertyuiop", "asdfghjkl", "zxcvbnm")
        for ((ri, letters) in sampleRows.withIndex()) {
            val row = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                if (ri == 1) setPadding(dp(10), 0, dp(10), 0)
            }
            if (ri == 2) {
                row.addView(previewKey(d, cfg, "中", cfg.accentColor, Color.WHITE, 9f, gap, 1.3f))
            }
            for (ch in letters) {
                row.addView(previewKey(d, cfg, ch.toString(), cfg.keyColor, cfg.textPrimary, 11f, gap))
            }
            if (ri == 2) {
                row.addView(
                    previewKey(d, cfg, "⌫", cfg.keySpecialColor, cfg.textSecondary, 10f, gap, 1.3f)
                )
            }
            container.addView(
                row,
                LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, dp(28))
            )
        }

        val bottom = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        bottom.addView(previewKey(d, cfg, "符", cfg.keySpecialColor, cfg.textSecondary, 9f, gap, 1f))
        bottom.addView(previewKey(d, cfg, "空格", cfg.accentColor, Color.WHITE, 9f, gap, 3f))
        bottom.addView(previewKey(d, cfg, "⏎", cfg.accentColor, Color.WHITE, 10f, gap, 1f))
        container.addView(
            bottom,
            LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, dp(26))
        )

        val stripLabel = if (cfg.t9StripPosition == KeyboardConfig.STRIP_LEFT) "9键左侧竖栏" else "9键下方横排"
        container.addView(
            TextView(this).apply {
                text = "实时预览 · 高度 ${cfg.keyboardHeightDp}dp · 圆角 ${cfg.cornerRadiusDp}dp · $stripLabel"
                textSize = 10f
                gravity = Gravity.CENTER
                setTextColor(cfg.textSecondary)
                setPadding(0, dp(5), 0, dp(1))
            }
        )
    }

    private fun previewPill(
        d: Float,
        cfg: KeyboardConfig,
        label: String,
        bg: Int,
        fg: Int,
        stroke: Int?
    ): TextView = TextView(this).apply {
        text = label
        textSize = minOf(13f, cfg.candidateTextSizeSp * 0.65f)
        setTextColor(fg)
        background = KeyboardDrawables.makePillDrawable(d, cfg, bg, stroke)
        setPadding(dp(8), dp(3), dp(8), dp(3))
        layoutParams = LinearLayout.LayoutParams(
            LinearLayout.LayoutParams.WRAP_CONTENT,
            LinearLayout.LayoutParams.WRAP_CONTENT
        ).apply { setMargins(0, 0, dp(4), 0) }
    }

    private fun previewKey(
        d: Float,
        cfg: KeyboardConfig,
        label: String,
        bg: Int,
        fg: Int,
        sizeSp: Float,
        gapPx: Int,
        weight: Float = 1f
    ): TextView = TextView(this).apply {
        text = label
        textSize = sizeSp
        gravity = Gravity.CENTER
        includeFontPadding = false
        setTextColor(fg)
        background = KeyboardDrawables.makeKeyDrawable(d, cfg, bg, ripple = false)
        layoutParams = LinearLayout.LayoutParams(
            0, LinearLayout.LayoutParams.MATCH_PARENT, weight
        ).apply { setMargins(gapPx, gapPx, gapPx, gapPx) }
    }

    private fun rebuildConfigControls() {
        for (c in listOf(contMaterial, contSize, contLayout, contGesture, contFeedback, contMemory, contFuzzy)) {
            c.removeAllViews()
        }

        // 外观 · 材质与形状
        addSegmentedRow(
            contMaterial,
            "键帽风格",
            listOf("flat" to "扁平", "outlined" to "描边", "elevated" to "立体"),
            currentConfig.keyStyle
        ) { v -> updateConfig(currentConfig.copy(keyStyle = v), markCustom = true) }
        addSeekRow(contMaterial, "圆角半径", currentConfig.cornerRadiusDp, 0, 18, "dp") { v ->
            updateConfig(currentConfig.copy(cornerRadiusDp = v), markCustom = true)
        }
        addSeekRow(contMaterial, "按键间距", currentConfig.keyGapDp, 1, 6, "dp") { v ->
            updateConfig(currentConfig.copy(keyGapDp = v), markCustom = true)
        }

        // 外观 · 尺寸与字体
        addSeekRow(contSize, "键盘高度", currentConfig.keyboardHeightDp, 186, 270, "dp") { v ->
            updateConfig(currentConfig.copy(keyboardHeightDp = v), markCustom = true)
        }
        addSeekRow(contSize, "键帽字号", currentConfig.keyTextSizeSp, 15, 24, "sp") { v ->
            updateConfig(currentConfig.copy(keyTextSizeSp = v), markCustom = true)
        }
        addSeekRow(contSize, "候选字号", currentConfig.candidateTextSizeSp, 15, 24, "sp") { v ->
            updateConfig(currentConfig.copy(candidateTextSizeSp = v), markCustom = true)
        }
        addSegmentedRow(
            contSize,
            "展开网格列数",
            listOf("3" to "3列", "4" to "4列", "5" to "5列"),
            currentConfig.gridColumns.toString()
        ) { v -> updateConfig(currentConfig.copy(gridColumns = v.toInt()), markCustom = true) }

        // 键位 · 布局结构
        addSegmentedRow(
            contLayout,
            "九键拼音条",
            listOf(KeyboardConfig.STRIP_BELOW to "下方横排", KeyboardConfig.STRIP_LEFT to "左侧竖栏"),
            currentConfig.t9StripPosition
        ) { v -> updateConfig(currentConfig.copy(t9StripPosition = v), markCustom = true) }
        addSwitchRow(contLayout, "26 键顶部数字行 (1–0)", currentConfig.showNumberRow) { on ->
            updateConfig(currentConfig.copy(showNumberRow = on), markCustom = true)
        }
        addSwitchRow(contLayout, "工具栏显示 9/26 键按钮", currentConfig.showLayoutBtn) { on ->
            updateConfig(currentConfig.copy(showLayoutBtn = on), markCustom = true)
        }
        addSwitchRow(contLayout, "工具栏显示 v / u 快捷按钮", currentConfig.showVuButtons) { on ->
            updateConfig(currentConfig.copy(showVuButtons = on), markCustom = true)
        }

        // 键位 · 手势与快捷符号
        addSwitchRow(contGesture, "九键上滑输入对应数字", currentConfig.showQuickDigitsOnSwipe) { on ->
            updateConfig(currentConfig.copy(showQuickDigitsOnSwipe = on), markCustom = true)
        }

        val d = resources.displayMetrics.density
        val gestureRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(0, dp(6), 0, dp(6))
        }
        fun primaryButton(label: String, weight: Float, onClick: () -> Unit): TextView =
            TextView(this).apply {
                text = label
                textSize = 13f
                gravity = Gravity.CENTER
                setPadding(dp(8), dp(10), dp(8), dp(10))
                setTextColor(Color.WHITE)
                background = GradientDrawable().apply {
                    shape = GradientDrawable.RECTANGLE
                    cornerRadius = 8f * d
                    setColor(getColor(R.color.key_accent))
                }
                setOnClickListener { onClick() }
                layoutParams = LinearLayout.LayoutParams(
                    0, LinearLayout.LayoutParams.WRAP_CONTENT, weight
                ).apply { setMargins(dp(2), 0, dp(2), 0) }
            }
        gestureRow.addView(primaryButton("✨ 键位与四向手势编辑", 1.6f) { showGestureEditorDialog() })
        gestureRow.addView(primaryButton("极客四向预设", 1f) {
            updateConfig(currentConfig.copy(keyBindings = GesturePresets.geekBindings()), markCustom = true)
            toast("已应用极客四向预设")
        })
        contGesture.addView(gestureRow)

        addQuickPunctSlotsEditor(contGesture)

        // 习惯 · 反馈手感
        addSegmentedRow(
            contFeedback,
            "震动反馈",
            listOf("0" to "关", "1" to "轻", "2" to "中", "3" to "强"),
            currentConfig.hapticStrength.toString()
        ) { v -> updateConfig(currentConfig.copy(hapticStrength = v.toInt()), markCustom = true) }
        addSwitchRow(contFeedback, "按键声音（跟随系统音量）", currentConfig.soundEnabled) { on ->
            updateConfig(currentConfig.copy(soundEnabled = on), markCustom = true)
        }
        addSwitchRow(contFeedback, "26 键按键气泡预览", currentConfig.popupPreview) { on ->
            updateConfig(currentConfig.copy(popupPreview = on), markCustom = true)
        }

        // 习惯 · 词频记忆
        addSegmentedRow(
            contMemory,
            "记忆时长（防手误 / 长期偏好）",
            listOf("3" to "3天", "7" to "7天", "30" to "30天", "90" to "90天", "365" to "1年"),
            currentConfig.memoryHalfLifeDays.toString()
        ) { v -> updateConfig(currentConfig.copy(memoryHalfLifeDays = v.toInt()), markCustom = true) }
        addSegmentedRow(
            contMemory,
            "记忆门槛（几次才记住，防手误）",
            listOf("1" to "1次即记", "2" to "2次确认", "3" to "3次常用"),
            currentConfig.memoryMinCount.toString()
        ) { v -> updateConfig(currentConfig.copy(memoryMinCount = v.toInt()), markCustom = true) }
        contMemory.addView(
            TextView(this).apply {
                text = "提示：输入时【长按任意候选词】可主动「★ 置顶」为最高权重，或「忘掉」清除记忆。"
                textSize = 11f
                setTextColor(getColor(R.color.text_muted))
                setPadding(0, dp(4), 0, dp(2))
            }
        )

        // 习惯 · 模糊音（bit 位与 engine/src/lexicon.hpp 的 FuzzyFlag 一致）
        val fuzzyPairs = listOf(
            "z / zh" to (1 shl 0),
            "c / ch" to (1 shl 1),
            "s / sh" to (1 shl 2),
            "l / n" to (1 shl 3),
            "f / h" to (1 shl 4),
            "r / l" to (1 shl 5),
            "an / ang" to (1 shl 6),
            "en / eng" to (1 shl 7),
            "in / ing" to (1 shl 8),
            "ian / iang" to (1 shl 9),
            "uan / uang" to (1 shl 10)
        )
        for ((label, bit) in fuzzyPairs) {
            addSwitchRow(contFuzzy, "模糊音 $label", (currentConfig.fuzzyFlags and bit) != 0) { on ->
                val flags = if (on) {
                    currentConfig.fuzzyFlags or bit
                } else {
                    currentConfig.fuzzyFlags and bit.inv()
                }
                updateConfig(currentConfig.copy(fuzzyFlags = flags), markCustom = true)
            }
        }
    }

    private fun addQuickPunctSlotsEditor(parent: LinearLayout) {
        val d = resources.displayMetrics.density
        parent.addView(
            TextView(this).apply {
                text = "1 键滑动快捷符号（点击替换对应位置）"
                textSize = 13f
                setTextColor(getColor(R.color.text_secondary))
                setPadding(0, dp(10), 0, dp(4))
            }
        )
        val row = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(0, 0, 0, dp(4))
        }
        val slots = currentConfig.quickPuncts.toMutableList()
        for (i in 0 until 6) {
            val label = slots.getOrElse(i) { KeyboardConfig.DEFAULT_QUICK_PUNCTS[i] }
            val chip = TextView(this).apply {
                text = label
                textSize = 14f
                gravity = Gravity.CENTER
                setPadding(dp(4), dp(8), dp(4), dp(8))
                setTextColor(getColor(R.color.text_primary))
                background = GradientDrawable().apply {
                    shape = GradientDrawable.RECTANGLE
                    cornerRadius = 8f * d
                    setColor(getColor(R.color.key_special))
                    setStroke(maxOf(1, dp(1)), getColor(R.color.panel_stroke))
                }
                setOnClickListener { showQuickPunctPicker(i) }
            }
            row.addView(
                chip,
                LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f).apply {
                    setMargins(dp(2), 0, dp(2), 0)
                }
            )
        }
        parent.addView(row)
    }

    private fun showQuickPunctPicker(slotIndex: Int) {
        val pool = arrayOf(
            "“”", "（）", "《》", "【】", "—", "～", "@", "#",
            "%", "¥", "$", "·", "/", "+", "=", "*", "……", "‘’"
        )
        val current = currentConfig.quickPuncts.getOrElse(slotIndex) { "" }
        AlertDialog.Builder(this)
            .setTitle("替换第 ${slotIndex + 1} 个位置（当前：$current）")
            .setItems(pool) { _, which ->
                val updated = currentConfig.quickPuncts.toMutableList()
                while (updated.size < 6) updated.add(KeyboardConfig.DEFAULT_QUICK_PUNCTS[updated.size])
                updated[slotIndex] = pool[which]
                updateConfig(currentConfig.copy(quickPuncts = updated), markCustom = true)
                rebuildConfigControls()
            }
            .setNeutralButton("自定义输入") { _, _ ->
                val input = EditText(this).apply {
                    setText(current)
                    hint = "输入任意符号或短语"
                    setPadding(dp(16), dp(12), dp(16), dp(12))
                }
                AlertDialog.Builder(this)
                    .setTitle("自定义第 ${slotIndex + 1} 个位置")
                    .setView(input)
                    .setPositiveButton("确定") { _, _ ->
                        val v = input.text?.toString()?.trim().orEmpty()
                        if (v.isNotEmpty()) {
                            val updated = currentConfig.quickPuncts.toMutableList()
                            while (updated.size < 6) updated.add(KeyboardConfig.DEFAULT_QUICK_PUNCTS[updated.size])
                            updated[slotIndex] = v
                            updateConfig(currentConfig.copy(quickPuncts = updated), markCustom = true)
                            rebuildConfigControls()
                        }
                    }
                    .setNegativeButton("取消", null)
                    .show()
            }
            .setNegativeButton("取消", null)
            .show()
    }

    private fun addSegmentedRow(
        parent: LinearLayout,
        title: String,
        options: List<Pair<String, String>>,
        selected: String,
        onSelect: (String) -> Unit
    ) {
        val d = resources.displayMetrics.density
        parent.addView(
            TextView(this).apply {
                text = title
                textSize = 13f
                setTextColor(getColor(R.color.text_secondary))
                setPadding(0, dp(6), 0, dp(4))
            }
        )
        val row = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(0, 0, 0, dp(4))
        }
        for ((value, label) in options) {
            val active = value == selected
            val chip = TextView(this).apply {
                text = label
                textSize = 12f
                gravity = Gravity.CENTER
                setPadding(dp(10), dp(7), dp(10), dp(7))
                setTextColor(if (active) Color.WHITE else getColor(R.color.text_secondary))
                background = GradientDrawable().apply {
                    shape = GradientDrawable.RECTANGLE
                    cornerRadius = 8f * d
                    setColor(if (active) getColor(R.color.key_accent) else getColor(R.color.key_special))
                }
                setOnClickListener {
                    onSelect(value)
                    rebuildConfigControls()
                }
            }
            row.addView(
                chip,
                LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f).apply {
                    setMargins(dp(2), 0, dp(2), 0)
                }
            )
        }
        parent.addView(row)
    }

    private fun addSeekRow(
        parent: LinearLayout,
        title: String,
        value: Int,
        min: Int,
        max: Int,
        unit: String,
        onChange: (Int) -> Unit
    ) {
        val label = TextView(this).apply {
            text = "$title：$value$unit"
            textSize = 13f
            setTextColor(getColor(R.color.text_secondary))
            setPadding(0, dp(6), 0, 0)
        }
        val seek = SeekBar(this).apply {
            this.max = max - min
            progress = (value - min).coerceIn(0, max - min)
            setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
                override fun onProgressChanged(sb: SeekBar?, p: Int, fromUser: Boolean) {
                    if (!fromUser) return
                    val v = min + p
                    label.text = "$title：$v$unit"
                    onChange(v)
                }
                override fun onStartTrackingTouch(sb: SeekBar?) {}
                override fun onStopTrackingTouch(sb: SeekBar?) {}
            })
        }
        parent.addView(label)
        parent.addView(seek)
    }

    private fun addSwitchRow(
        parent: LinearLayout,
        title: String,
        checked: Boolean,
        onToggle: (Boolean) -> Unit
    ) {
        val sw = Switch(this).apply {
            text = title
            textSize = 13f
            isChecked = checked
            setTextColor(getColor(R.color.text_primary))
            setPadding(0, dp(6), 0, dp(6))
            setOnCheckedChangeListener { _, isChecked -> onToggle(isChecked) }
        }
        parent.addView(sw)
    }

    // ---- Per-key 4-way swipe gesture editor -------------------------------

    private fun gestureActionLabel(action: String): String = when {
        action.isEmpty() -> "默认/无"
        action.startsWith("text:") -> action.substring(5)
        action == "act:clear" -> "重输"
        action == "act:symbols" -> "符号面板"
        action == "act:emoji" -> "表情面板"
        action == "act:mode" -> "中/En"
        action == "act:layout" -> "9/26键"
        action == "act:backspace" -> "删除"
        action == "act:enter" -> "回车"
        else -> action
    }

    private fun showGestureEditorDialog() {
        val d = resources.displayMetrics.density
        var t9Grid = true
        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(14), dp(10), dp(14), dp(4))
        }
        val chipsRow = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        val grid = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        val hint = TextView(this).apply {
            text = "点击按键设置 ↑↓←→ 四向手势；带高亮边框的按键已自定义"
            textSize = 11f
            setTextColor(getColor(R.color.text_muted))
            setPadding(0, dp(8), 0, dp(4))
        }

        fun renderGrid() {
            grid.removeAllViews()
            fun keyCell(tag: String, label: String): TextView {
                val acts = currentConfig.keyBindings[tag]
                val custom = acts != null && !acts.isEmpty()
                return TextView(this).apply {
                    text = label
                    textSize = 13f
                    gravity = Gravity.CENTER
                    includeFontPadding = false
                    setPadding(dp(2), dp(8), dp(2), dp(8))
                    setTextColor(if (custom) Color.WHITE else getColor(R.color.text_primary))
                    background = GradientDrawable().apply {
                        shape = GradientDrawable.RECTANGLE
                        cornerRadius = 8f * d
                        setColor(getColor(R.color.key_special))
                        setStroke(
                            if (custom) maxOf(2, dp(2)) else maxOf(1, dp(1)),
                            if (custom) getColor(R.color.key_accent) else getColor(R.color.panel_stroke)
                        )
                    }
                    setOnClickListener {
                        showSingleKeyBindingDialog(tag, label.replace("\n", " ")) { renderGrid() }
                    }
                }
            }
            fun addRow(cells: List<Pair<String, String>>) {
                val row = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
                for ((tag, label) in cells) {
                    row.addView(
                        keyCell(tag, label),
                        LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)
                            .apply { setMargins(dp(2), dp(2), dp(2), dp(2)) }
                    )
                }
                grid.addView(row)
            }
            if (t9Grid) {
                addRow(
                    listOf(
                        "digit:2" to "2\nabc", "digit:3" to "3\ndef",
                        "digit:4" to "4\nghi", "digit:5" to "5\njkl"
                    )
                )
                addRow(
                    listOf(
                        "digit:6" to "6\nmno", "digit:7" to "7\npqrs",
                        "digit:8" to "8\ntuv", "digit:9" to "9\nwxyz"
                    )
                )
                addRow(listOf("space" to "0\n空格"))
            } else {
                addRow("qwertyuiop".map { "letter:$it" to it.toString() })
                addRow("asdfghjkl".map { "letter:$it" to it.toString() })
                addRow("zxcvbnm".map { "letter:$it" to it.toString() })
            }
        }

        fun renderChips() {
            chipsRow.removeAllViews()
            for (isT9 in listOf(true, false)) {
                val active = isT9 == t9Grid
                val chip = TextView(this).apply {
                    text = if (isT9) "9 键" else "26 键"
                    textSize = 13f
                    gravity = Gravity.CENTER
                    setPadding(dp(10), dp(7), dp(10), dp(7))
                    setTextColor(if (active) Color.WHITE else getColor(R.color.text_secondary))
                    background = GradientDrawable().apply {
                        shape = GradientDrawable.RECTANGLE
                        cornerRadius = 8f * d
                        setColor(if (active) getColor(R.color.key_accent) else getColor(R.color.key_special))
                    }
                    setOnClickListener {
                        if (t9Grid != isT9) {
                            t9Grid = isT9
                            renderChips()
                            renderGrid()
                        }
                    }
                }
                chipsRow.addView(
                    chip,
                    LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)
                        .apply { setMargins(dp(2), 0, dp(2), 0) }
                )
            }
        }

        val clearBtn = TextView(this).apply {
            text = "清空全部手势"
            textSize = 13f
            gravity = Gravity.CENTER
            setPadding(dp(10), dp(10), dp(10), dp(10))
            setTextColor(getColor(R.color.text_secondary))
            background = GradientDrawable().apply {
                shape = GradientDrawable.RECTANGLE
                cornerRadius = 8f * d
                setColor(getColor(R.color.key_special))
                setStroke(maxOf(1, dp(1)), getColor(R.color.panel_stroke))
            }
            setOnClickListener {
                updateConfig(
                    currentConfig.copy(keyBindings = GesturePresets.defaultBindings()),
                    markCustom = true
                )
                renderGrid()
                toast("已清空全部手势")
            }
        }

        root.addView(chipsRow)
        root.addView(hint)
        root.addView(grid)
        root.addView(
            clearBtn,
            LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT
            ).apply { setMargins(0, dp(8), 0, dp(2)) }
        )
        renderGrid()
        renderChips()

        AlertDialog.Builder(this)
            .setTitle("✨ 键位与四向手势编辑")
            .setView(ScrollView(this).apply { addView(root) })
            .setPositiveButton("完成", null)
            .show()
    }

    private fun showSingleKeyBindingDialog(tag: String, displayLabel: String, onChanged: () -> Unit) {
        val d = resources.displayMetrics.density
        val dirLabels = listOf("up" to "↑ 上滑", "down" to "↓ 下滑", "left" to "← 左滑", "right" to "→ 右滑")
        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(18), dp(10), dp(18), dp(4))
        }
        val rows = HashMap<String, TextView>()
        fun currentActions(): SwipeActions = currentConfig.keyBindings[tag] ?: SwipeActions()
        fun refreshRows() {
            val acts = currentActions()
            for ((dir, prefix) in dirLabels) {
                rows[dir]?.text = "$prefix：${gestureActionLabel(acts.get(dir))}"
            }
        }
        for ((dir, _) in dirLabels) {
            val row = TextView(this).apply {
                textSize = 14f
                setTextColor(getColor(R.color.text_primary))
                setPadding(dp(12), dp(11), dp(12), dp(11))
                background = GradientDrawable().apply {
                    shape = GradientDrawable.RECTANGLE
                    cornerRadius = 8f * d
                    setColor(getColor(R.color.key_special))
                    setStroke(maxOf(1, dp(1)), getColor(R.color.panel_stroke))
                }
                setOnClickListener {
                    showActionPickerDialog(currentActions().get(dir)) { newAction ->
                        val acts = currentActions().withDir(dir, newAction)
                        val updated = currentConfig.keyBindings.toMutableMap()
                        if (acts.isEmpty()) updated.remove(tag) else updated[tag] = acts
                        updateConfig(currentConfig.copy(keyBindings = updated), markCustom = true)
                        refreshRows()
                        onChanged()
                    }
                }
            }
            rows[dir] = row
            root.addView(
                row,
                LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT,
                    LinearLayout.LayoutParams.WRAP_CONTENT
                ).apply { setMargins(0, 0, 0, dp(6)) }
            )
        }
        refreshRows()
        AlertDialog.Builder(this)
            .setTitle("键位手势：$displayLabel")
            .setView(root)
            .setPositiveButton("完成", null)
            .show()
    }

    private fun showActionPickerDialog(current: String, onPick: (String) -> Unit) {
        val labels = arrayOf("默认/无", "重输", "符号面板", "表情面板", "中/En", "9/26键", "删除", "回车")
        val values = arrayOf(
            "", "act:clear", "act:symbols", "act:emoji",
            "act:mode", "act:layout", "act:backspace", "act:enter"
        )
        AlertDialog.Builder(this)
            .setTitle("选择滑动动作（当前：${gestureActionLabel(current)}）")
            .setItems(labels) { _, which -> onPick(values[which]) }
            .setNeutralButton("自定义字符/短语") { _, _ ->
                val input = EditText(this).apply {
                    setText(if (current.startsWith("text:")) current.substring(5) else "")
                    hint = "输入要上屏的字符或短语"
                    setPadding(dp(16), dp(12), dp(16), dp(12))
                }
                AlertDialog.Builder(this)
                    .setTitle("自定义滑动输入")
                    .setView(input)
                    .setPositiveButton("确定") { _, _ ->
                        val v = input.text?.toString()?.trim().orEmpty()
                        if (v.isNotEmpty()) onPick("text:$v")
                    }
                    .setNegativeButton("取消", null)
                    .show()
            }
            .setNegativeButton("取消", null)
            .show()
    }

    private fun showExportDialog() {
        val json = currentConfig.toJsonString(pretty = true)
        val cm = getSystemService(Context.CLIPBOARD_SERVICE) as? ClipboardManager
        cm?.setPrimaryClip(ClipData.newPlainText("代号：野草配置", json))
        toast("配置 JSON 已复制到剪贴板")
        val view = EditText(this).apply {
            setText(json)
            textSize = 12f
            isFocusable = true
            setPadding(dp(16), dp(12), dp(16), dp(12))
        }
        AlertDialog.Builder(this)
            .setTitle("导出配置 JSON（已复制）")
            .setView(view)
            .setPositiveButton("确定", null)
            .show()
    }

    private fun showImportDialog() {
        val input = EditText(this).apply {
            hint = "在此粘贴配置 JSON"
            textSize = 12f
            minLines = 6
            setPadding(dp(16), dp(12), dp(16), dp(12))
        }
        AlertDialog.Builder(this)
            .setTitle("导入配置 JSON")
            .setView(input)
            .setPositiveButton("应用") { _, _ ->
                val raw = input.text?.toString()?.trim().orEmpty()
                runCatching { KeyboardConfig.fromJsonString(raw, currentConfig) }
                    .onSuccess { cfg ->
                        updateConfig(cfg)
                        rebuildConfigControls()
                        toast("已导入并应用配置")
                    }
                    .onFailure {
                        toast("JSON 格式有误：${it.message}")
                    }
            }
            .setNegativeButton("取消", null)
            .show()
    }

    private fun toast(msg: String) {
        Toast.makeText(this, msg, Toast.LENGTH_SHORT).show()
    }

    private fun dp(v: Int): Int = (v * resources.displayMetrics.density + 0.5f).toInt()

    private companion object {
        const val IME_ID_PREFIX = "com.objectforest.ime/"
    }
}
