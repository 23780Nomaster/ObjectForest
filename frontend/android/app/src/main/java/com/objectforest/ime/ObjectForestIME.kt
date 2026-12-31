package com.objectforest.ime

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Color
import android.graphics.drawable.ColorDrawable
import android.media.AudioManager
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.os.VibrationEffect
import android.os.Vibrator
import android.os.VibratorManager
import android.text.InputType
import android.view.Gravity
import android.view.HapticFeedbackConstants
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.SoundEffectConstants
import android.view.View
import android.view.ViewGroup
import android.inputmethodservice.InputMethodService
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputMethodManager
import android.widget.FrameLayout
import android.widget.HorizontalScrollView
import android.widget.LinearLayout
import android.widget.PopupWindow
import android.widget.ScrollView
import android.widget.TextView
import java.util.concurrent.Executors
import java.util.concurrent.RejectedExecutionException

/**
 * Offline pinyin IME: 26-key QWERTY + 9-key T9 + symbol keypad + v/u modes.
 * All engine queries run on a single background executor; results are applied on the
 * main thread only if their generation counter still matches the latest input state.
 */
class ObjectForestIME : InputMethodService() {

    private companion object {
        const val TOP_K = 50
        const val CTX_MAX = 64
        const val T9_STRIP_LIMIT = 30
        const val BACKSPACE_REPEAT_DELAY_MS = 420L
        const val BACKSPACE_REPEAT_INTERVAL_MS = 60L
        const val EMOJI_PAGE = 300
        const val COMMIT_FEEDBACK_WINDOW_MS = 5000L

        val PUNCT_CN = mapOf(
            ',' to "，", '.' to "。", '?' to "？", '!' to "！", ';' to "；", ':' to "：",
            '(' to "（", ')' to "）", '<' to "《", '>' to "》"
        )
    }

    private lateinit var rootView: View
    private lateinit var toolbarRow: View
    private lateinit var keyboardFrame: FrameLayout
    private lateinit var candScroll: HorizontalScrollView
    private lateinit var candidateBar: LinearLayout
    private lateinit var pinyinBar: LinearLayout
    private lateinit var pinyinScroll: HorizontalScrollView
    private lateinit var leftPinyinScroll: ScrollView
    private lateinit var leftPinyinBar: LinearLayout
    private lateinit var keyboard26: View
    private lateinit var numberRow: View
    private lateinit var keyboard9Container: View
    private lateinit var keyboard9: View
    private lateinit var keypadSymbol: View
    private lateinit var candGridScroll: ScrollView
    private lateinit var candGridContainer: LinearLayout
    private lateinit var emojiPanel: View
    private lateinit var emojiCategoryBar: LinearLayout
    private lateinit var emojiGridScroll: ScrollView
    private lateinit var emojiGridContainer: LinearLayout
    private lateinit var btnEmojiSearch: TextView
    private lateinit var btnEmojiClose: TextView
    private lateinit var btnLayout: TextView
    private lateinit var btnImeSwitch: TextView
    private lateinit var btnVuV: TextView
    private lateinit var btnVuU: TextView
    private lateinit var btnSubTool: TextView
    private lateinit var btnExpand: TextView

    private val modeKeys = ArrayList<TextView>()
    private val symbolKeys = ArrayList<Pair<TextView, String>>() // (view, idleLabel)
    private val letterKeys = ArrayList<Pair<TextView, Char>>()
    private val allNormalKeys = ArrayList<TextView>()
    private val allSpecialKeys = ArrayList<TextView>()
    private val allAccentKeys = ArrayList<TextView>()
    private val allT9Keys = ArrayList<TextView>()
    private val allSymbolKeys = ArrayList<TextView>()
    private val allNumRowKeys = ArrayList<TextView>()
    private var viewReady = false
    private var config: KeyboardConfig = KeyboardPresets.gboardDark
    private var appliedConfigVersion = -1
    private var emojiPanelVisible = false
    private var emojiSearchActive = false
    private var emojiCategoryIndex = 0
    private var emojiAll: List<String>? = null
    private var emojiAllShown = 0
    private var returnToT9OnCn = false
    private var keyPopup: PopupWindow? = null
    private var keyPopupText: TextView? = null
    private var punctPopup: PopupWindow? = null
    private var candActionPopup: PopupWindow? = null
    private val punctChips = ArrayList<TextView>()
    private var quickPuncts: List<String> = KeyboardConfig.DEFAULT_QUICK_PUNCTS
    private val idleLeftPuncts = listOf("，", "。", "？", "！", "、", "…", "；", "：")
    private val emojiCategories: List<Pair<String, List<String>>> =
        EmojiCatalog.curated + (EmojiCatalog.ALL_LABEL to emptyList<String>())
    private var punctActiveIndex = -1
    private var punctPopupLeft = 0f
    private var punctPopupWidth = 1f
    private val dismissPopupRunnable = Runnable { runCatching { keyPopup?.dismiss() } }
    private var showPunctRunnable: Runnable? = null

    private val mainHandler = Handler(Looper.getMainLooper())
    private val executor = Executors.newSingleThreadExecutor { r ->
        Thread(r, "of-ime-query").apply { isDaemon = true }
    }

    private lateinit var vuMode: VUMode

    // Input mode state (main thread only).
    private var cnMode = true
    private var t9Mode = false
    private var symbolKeypadVisible = false
    private var candGridExpanded = false
    private var enShiftState = 0      // 0 = lower, 1 = one-shot upper, 2 = caps lock
    private var preedit = ""          // 26-key pinyin / VU preedit
    private var t9Digits = ""
    private var t9Pinyins: List<String> = emptyList()
    private var t9Selected = 0
    private var t9FilterSelected = false
    private var t9LockedPinyin = ""
    private var t9LockedLen = 0
    private var candidates: List<EngineCandidate> = emptyList()
    private var coinedPinyin = ""     // accumulated across partial commits for auto phrase coining
    private var coinedWord = ""
    private var composingText = ""
    private var queryPending = false
    private var queryGen = 0
    private var allowSurrounding = true
    private var quoteOpenSingle = false
    private var quoteOpenDouble = false
    private var backspaceRepeat: Runnable? = null
    private var lastCommitPinyin = ""
    private var lastCommitText = ""
    private var lastCommitTimeMs = 0L
    private var lastCommitNegRecorded = false
    private var lastPunctType = ""
    private var lastPunctAppId = ""
    private var lastPunctTimeMs = 0L

    private val engineListener: (EngineStatus) -> Unit = { status -> onEngineStatus(status) }

    override fun onCreate() {
        super.onCreate()
        vuMode = VUMode(ModelAssetManager.emojiFile(this).absolutePath)
        ModelAssetManager.addListener(this, engineListener)
    }

    override fun onDestroy() {
        cancelBackspaceRepeat()
        cancelPunctHold()
        mainHandler.removeCallbacks(dismissPopupRunnable)
        runCatching { keyPopup?.dismiss() }
        runCatching { punctPopup?.dismiss() }
        keyPopup = null
        punctPopup = null
        ModelAssetManager.removeListener(engineListener)
        // Native engine is process-scoped (ModelAssetManager.isReady stays true), so do
        // not release it here: the service can be recreated in the same process.
        executor.shutdownNow()
        super.onDestroy()
    }

    override fun onEvaluateFullscreenMode(): Boolean = false

    override fun onCreateInputView(): View {
        rootView = layoutInflater.inflate(R.layout.keyboard_view, null)
        toolbarRow = rootView.findViewById(R.id.toolbarRow)
        keyboardFrame = rootView.findViewById(R.id.keyboardFrame)
        candScroll = rootView.findViewById(R.id.candScroll)
        candidateBar = rootView.findViewById(R.id.candidateBar)
        pinyinBar = rootView.findViewById(R.id.pinyinBar)
        pinyinScroll = rootView.findViewById(R.id.pinyinScroll)
        leftPinyinScroll = rootView.findViewById(R.id.leftPinyinScroll)
        leftPinyinBar = rootView.findViewById(R.id.leftPinyinBar)
        keyboard26 = rootView.findViewById(R.id.keyboard26)
        numberRow = rootView.findViewById(R.id.numberRow)
        keyboard9Container = rootView.findViewById(R.id.keyboard9Container)
        keyboard9 = rootView.findViewById(R.id.keyboard9)
        keypadSymbol = rootView.findViewById(R.id.keypadSymbol)
        candGridScroll = rootView.findViewById(R.id.candGridScroll)
        candGridContainer = rootView.findViewById(R.id.candGridContainer)
        emojiPanel = rootView.findViewById(R.id.emojiPanel)
        emojiCategoryBar = rootView.findViewById(R.id.emojiCategoryBar)
        emojiGridScroll = rootView.findViewById(R.id.emojiGridScroll)
        emojiGridContainer = rootView.findViewById(R.id.emojiGridContainer)
        btnEmojiSearch = rootView.findViewById(R.id.btnEmojiSearch)
        btnEmojiClose = rootView.findViewById(R.id.btnEmojiClose)
        btnLayout = rootView.findViewById(R.id.btnLayout)
        btnImeSwitch = rootView.findViewById(R.id.btnImeSwitch)
        btnVuV = rootView.findViewById(R.id.btnVuV)
        btnVuU = rootView.findViewById(R.id.btnVuU)
        btnSubTool = rootView.findViewById(R.id.btnSubTool)
        btnExpand = rootView.findViewById(R.id.btnExpand)
        btnLayout.setOnClickListener {
            performKeyHaptic(it)
            onToggleLayout()
        }
        btnImeSwitch.setOnClickListener {
            performKeyHaptic(it)
            val imm = getSystemService(Context.INPUT_METHOD_SERVICE) as? InputMethodManager
            imm?.showInputMethodPicker()
        }
        btnImeSwitch.setOnLongClickListener {
            performKeyHaptic(it)
            toggleEmojiPanel()
            true
        }
        btnEmojiSearch.setOnClickListener {
            performKeyHaptic(it)
            emojiPanelVisible = false
            emojiSearchActive = true
            clearComposition(resetNative = false)
            updateKeyboardVisibility()
            updateSubToolUi()
            renderCandidates()
        }
        btnEmojiClose.setOnClickListener {
            performKeyHaptic(it)
            emojiPanelVisible = false
            emojiSearchActive = false
            updateKeyboardVisibility()
            updateSubToolUi()
        }
        btnSubTool.setOnClickListener {
            performKeyHaptic(it)
            onSubToolClicked()
        }
        btnExpand.setOnClickListener {
            performKeyHaptic(it)
            onToggleExpandGrid()
        }

        modeKeys.clear()
        symbolKeys.clear()
        letterKeys.clear()
        allNormalKeys.clear()
        allSpecialKeys.clear()
        allAccentKeys.clear()
        allT9Keys.clear()
        allSymbolKeys.clear()
        allNumRowKeys.clear()
        wireKeys(rootView)
        viewReady = true
        applyConfig(KeyboardConfigStore.load(this))
        appliedConfigVersion = KeyboardConfigStore.version
        return rootView
    }

    override fun onStartInput(info: EditorInfo?, restarting: Boolean) {
        super.onStartInput(info, restarting)
        updateEditorPolicy(info)
        clearComposition(resetNative = true)
    }

    override fun onStartInputView(info: EditorInfo?, restarting: Boolean) {
        super.onStartInputView(info, restarting)
        updateEditorPolicy(info)
        cancelBackspaceRepeat()
        clearComposition(resetNative = true)
        if (viewReady && appliedConfigVersion != KeyboardConfigStore.version) {
            applyConfig(KeyboardConfigStore.load(this))
            appliedConfigVersion = KeyboardConfigStore.version
        }
    }

    override fun onFinishInput() {
        cancelBackspaceRepeat()
        clearComposition(resetNative = true)
        super.onFinishInput()
    }

    // ---- editor policy -----------------------------------------------------

    private fun updateEditorPolicy(info: EditorInfo?) {
        if (info == null) {
            allowSurrounding = false
            return
        }
        val type = info.inputType
        val cls = type and InputType.TYPE_MASK_CLASS
        val variation = type and InputType.TYPE_MASK_VARIATION
        val sensitive = when (cls) {
            InputType.TYPE_CLASS_TEXT ->
                variation == InputType.TYPE_TEXT_VARIATION_PASSWORD ||
                    variation == InputType.TYPE_TEXT_VARIATION_WEB_PASSWORD ||
                    variation == InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD
            InputType.TYPE_CLASS_NUMBER ->
                variation == InputType.TYPE_NUMBER_VARIATION_PASSWORD
            else -> false
        }
        // Password / PIN fields: surrounding-text context is strictly disabled.
        allowSurrounding = !sensitive
    }

    private fun fetchLeftContext(shown: String?): String {
        if (!allowSurrounding) return ""
        val ic = currentInputConnection ?: return ""
        val want = CTX_MAX * 2 + (shown?.length ?: 0)
        val raw = try {
            ic.getTextBeforeCursor(want, 0)?.toString()
        } catch (_: Throwable) {
            null
        } ?: return ""
        var text = raw
        if (!shown.isNullOrEmpty() && text.endsWith(shown)) {
            text = text.substring(0, text.length - shown.length)
        }
        val nl = maxOf(text.lastIndexOf('\n'), text.lastIndexOf('\r'))
        if (nl >= 0) text = text.substring(nl + 1)
        return takeLastCodePoints(text, CTX_MAX)
    }

    private fun takeLastCodePoints(s: String, max: Int): String {
        if (s.isEmpty() || max <= 0) return ""
        var idx = s.length
        var count = 0
        while (idx > 0 && count < max) {
            idx = s.offsetByCodePoints(idx, -1)
            count++
        }
        return s.substring(idx)
    }

    // ---- query pipeline ----------------------------------------------------

    private fun isVuActive(): Boolean =
        cnMode && !t9Mode && preedit.isNotEmpty() && (preedit[0] == 'v' || preedit[0] == 'u')

    private fun isComposing(): Boolean = preedit.isNotEmpty() || t9Digits.isNotEmpty()

    private fun displayPreedit(): String {
        if (t9Mode) {
            if (t9Digits.isEmpty()) return ""
            val remDigits = if (t9LockedLen in 0..t9Digits.length) t9Digits.substring(t9LockedLen) else ""
            if (t9LockedPinyin.isNotEmpty()) {
                return if (remDigits.isEmpty()) t9LockedPinyin else t9LockedPinyin + "'" + remDigits
            }
            if (t9FilterSelected) return t9Pinyins.getOrNull(t9Selected) ?: t9Digits
            val top = t9Pinyins.firstOrNull()
            return if (top != null && top.length == t9Digits.length) top else t9Digits
        }
        return preedit
    }

    private fun updateComposingText() {
        updateSymbolKeysUi()
        val ic = currentInputConnection ?: return
        val shown = displayPreedit()
        if (shown == composingText) return
        try {
            if (shown.isEmpty()) {
                if (composingText.isNotEmpty()) {
                    ic.setComposingText("", 1)
                    ic.finishComposingText()
                }
                composingText = ""
            } else {
                ic.setComposingText(shown, 1)
                composingText = shown
            }
        } catch (_: Throwable) {
        }
    }

    private fun updateSymbolKeysUi() {
        if (!viewReady || symbolKeys.isEmpty()) return
        val composing = isComposing()
        val d = resources.displayMetrics.density
        for ((tv, idleLabel) in symbolKeys) {
            if (composing) {
                tv.text = "重输"
                tv.setTextColor(Color.WHITE)
                tv.background = KeyboardDrawables.makeKeyDrawable(d, config, config.accentColor)
            } else {
                tv.text = idleLabel
                val isT9 = idleLabel.contains('\n')
                tv.setTextColor(if (isT9) config.textPrimary else config.textSecondary)
                tv.background = KeyboardDrawables.makeKeyDrawable(
                    d, config, if (isT9) config.keyColor else config.keySpecialColor
                )
            }
        }
    }

    private fun requestQuery() {
        val gen = ++queryGen
        val t9 = t9Mode
        val rawPreedit = preedit
        val digits = t9Digits
        val selectedIdx = t9Selected
        val filterSelected = t9FilterSelected
        val lockedPinyin = t9LockedPinyin
        val lockedLen = t9LockedLen

        if (!t9 && rawPreedit.isEmpty()) {
            queryPending = false
            candidates = emptyList()
            renderCandidates()
            return
        }
        if (t9 && digits.isEmpty()) {
            queryPending = false
            t9Pinyins = emptyList()
            candidates = emptyList()
            updateComposingText()
            renderCandidates()
            renderPinyinStrip()
            return
        }

        val vu = !t9 && cnMode && rawPreedit.isNotEmpty() &&
            (rawPreedit[0] == 'v' || rawPreedit[0] == 'u')
        val context = if (vu) "" else fetchLeftContext(composingText)
        queryPending = true
        candidates = emptyList()
        renderCandidates()

        try {
            executor.execute {
                var pinyinsOut: List<String>? = null
                val out: List<EngineCandidate> = try {
                    when {
                        emojiSearchActive -> {
                            val py = if (t9) {
                                val pys = EngineBridge.queryT9Pinyins(digits)
                                pinyinsOut = pys
                                pys.getOrNull(selectedIdx) ?: ""
                            } else {
                                rawPreedit
                            }
                            vuMode.query("u$py").map { EngineCandidate(it, 1.0, "vu", 0) }
                        }
                        t9 -> {
                            if (lockedPinyin.isNotEmpty()) {
                                val remDigits =
                                    if (lockedLen in 0..digits.length) digits.substring(lockedLen) else ""
                                if (remDigits.isNotEmpty()) {
                                    val pys = EngineBridge.queryT9Pinyins(remDigits)
                                    pinyinsOut = pys
                                    if (ModelAssetManager.isReady) {
                                        val topRem = pys.firstOrNull()
                                            ?.takeIf { it.length == remDigits.length } ?: ""
                                        val fullPinyin =
                                            if (topRem.isNotEmpty()) lockedPinyin + "'" + topRem else ""
                                        val full = if (fullPinyin.isNotEmpty()) {
                                            EngineBridge.query(context, fullPinyin, TOP_K)
                                        } else {
                                            emptyList()
                                        }
                                        if (full.size >= 3) {
                                            full.map { c ->
                                                c.copy(
                                                    consumed = t9ConsumedFromPinyin(
                                                        fullPinyin, c.consumed, digits.length
                                                    )
                                                )
                                            }
                                        } else {
                                            EngineBridge.query(context, lockedPinyin, TOP_K)
                                                .map { c ->
                                                    val k = t9ConsumedFromPinyin(
                                                        lockedPinyin, c.consumed, digits.length
                                                    )
                                                    c.copy(consumed = if (k > 0) k else lockedLen)
                                                }
                                        }
                                    } else {
                                        emptyList()
                                    }
                                } else {
                                    pinyinsOut = emptyList()
                                    if (ModelAssetManager.isReady) {
                                        EngineBridge.query(context, lockedPinyin, TOP_K)
                                            .map { it.copy(consumed = 0) }
                                    } else {
                                        emptyList()
                                    }
                                }
                            } else {
                                val pys = EngineBridge.queryT9Pinyins(digits)
                                pinyinsOut = pys
                                if (ModelAssetManager.isReady) {
                                    if (filterSelected) {
                                        val py = pys.getOrNull(selectedIdx) ?: digits
                                        EngineBridge.query(context, py, TOP_K)
                                            .map { c ->
                                                c.copy(
                                                    consumed = t9ConsumedFromPinyin(
                                                        py, c.consumed, digits.length
                                                    )
                                                )
                                            }
                                    } else {
                                        EngineBridge.queryT9(context, digits, TOP_K)
                                    }
                                } else {
                                    emptyList()
                                }
                            }
                        }
                        vu -> vuMode.query(rawPreedit)
                            .map { EngineCandidate(it, 1.0, "vu", 0) }
                        else -> if (ModelAssetManager.isReady) {
                            EngineBridge.query(context, rawPreedit, TOP_K)
                        } else {
                            emptyList()
                        }
                    }
                } catch (_: Throwable) {
                    emptyList()
                }
                mainHandler.post {
                    if (gen != queryGen) return@post
                    queryPending = false
                    if (t9) {
                        t9Pinyins = pinyinsOut ?: emptyList()
                        if (t9Selected !in t9Pinyins.indices) t9Selected = 0
                        updateComposingText()
                    }
                    candidates = out
                    if (candidates.isEmpty() && candGridExpanded) {
                        candGridExpanded = false
                        updateKeyboardVisibility()
                    }
                    renderCandidates()
                    if (t9) renderPinyinStrip(
                        resetScroll = !filterSelected || lockedPinyin.isNotEmpty()
                    )
                }
            }
        } catch (_: RejectedExecutionException) {
            queryPending = false
        }
    }

    private fun onEngineStatus(status: EngineStatus) {
        if (status.ready) EngineBridge.setFuzzyFlags(config.fuzzyFlags)
        if (!viewReady) return
        if (status.ready) {
            if (isComposing()) requestQuery()
        } else if (candidates.isEmpty()) {
            renderCandidates()
        }
    }

    private fun runBackground(task: () -> Unit) {
        try {
            executor.execute {
                try {
                    task()
                } catch (_: Throwable) {
                }
            }
        } catch (_: RejectedExecutionException) {
        }
    }

    // ---- key handling ------------------------------------------------------

    private fun onLetter(ch: Char) {
        if (!cnMode) {
            val out = if (enShiftState > 0) ch.uppercaseChar() else ch
            insertRaw(out.toString())
            if (enShiftState == 1) {
                enShiftState = 0
                updateLetterCaseUi()
                updateSubToolUi()
            }
            return
        }
        if (t9Mode) return
        preedit += ch
        updateSubToolUi()
        updateComposingText()
        requestQuery()
    }

    private fun onDigit(digit: Char) {
        // Symbol keypad digits 0..9 always insert literal numbers (even when t9Mode is active),
        // except when v-number mode ("v123") is actively composing.
        if (symbolKeypadVisible && !isVuActive()) {
            commitCompositionTop()
            insertRaw(digit.toString())
            return
        }
        if (!cnMode) {
            insertRaw(digit.toString())
            return
        }
        if (t9Mode) {
            if (digit !in '2'..'9') return
            t9Digits += digit
            t9Selected = 0
            t9FilterSelected = t9LockedLen > 0
            t9Pinyins = emptyList()
            updateComposingText()
            requestQuery()
            return
        }
        if (preedit.isEmpty()) {
            insertRaw(digit.toString())
            return
        }
        // v-number mode: "v" or "v<digits>" accepts more digits.
        if (preedit[0] == 'v' &&
            (preedit.length == 1 || preedit.substring(1).all { it in '0'..'9' })
        ) {
            preedit += digit
            updateComposingText()
            requestQuery()
            return
        }
        if (digit in '1'..'5') {
            val idx = digit - '1'
            if (idx in candidates.indices) commitCandidate(idx)
        }
        // Out-of-range digits are consumed while composing.
    }

    private fun onSpace() {
        if (isComposing()) {
            if (candidates.isNotEmpty()) commitCandidate(0) else commitRawComposition()
        } else {
            insertRaw(" ")
        }
    }

    private fun onEnter() {
        if (isComposing()) {
            commitRawComposition()
            return
        }
        if (!sendDefaultEditorAction(true)) {
            val ic = currentInputConnection ?: return
            ic.sendKeyEvent(KeyEvent(KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_ENTER))
            ic.sendKeyEvent(KeyEvent(KeyEvent.ACTION_UP, KeyEvent.KEYCODE_ENTER))
        }
    }

    private fun onPunctKey(ch: Char) {
        commitCompositionTop()
        val out = if (cnMode) PUNCT_CN[ch] ?: ch.toString() else ch.toString()
        insertRaw(out)
    }

    private fun onLiteral(text: String) {
        commitCompositionTop()
        insertRaw(text)
    }

    private fun onQuote(ch: Char) {
        if (ch == '\'' && cnMode && !t9Mode && preedit.isNotEmpty() && !isVuActive()) {
            onInsertApostrophe()
            if (symbolKeypadVisible) {
                symbolKeypadVisible = false
                updateKeyboardVisibility()
            }
            return
        }
        commitCompositionTop()
        if (!cnMode) {
            insertRaw(ch.toString())
            return
        }
        val out = if (ch == '\'') {
            val open = !quoteOpenSingle
            quoteOpenSingle = open
            if (open) "‘" else "’"
        } else {
            val open = !quoteOpenDouble
            quoteOpenDouble = open
            if (open) "“" else "”"
        }
        insertRaw(out)
    }

    private fun onInsertApostrophe() {
        if (!cnMode || t9Mode || preedit.isEmpty() || isVuActive()) return
        if (preedit.last() == '\'') return
        preedit += '\''
        updateComposingText()
        requestQuery()
    }

    private fun onSubToolClicked() {
        if (emojiSearchActive) {
            emojiSearchActive = false
            clearComposition(resetNative = false)
            updateSubToolUi()
        } else if (!cnMode && !t9Mode) {
            enShiftState = (enShiftState + 1) % 3
            updateLetterCaseUi()
            updateSubToolUi()
        } else if (cnMode && !t9Mode && preedit.isNotEmpty() && !isVuActive()) {
            onInsertApostrophe()
        }
    }

    private fun onToggleExpandGrid() {
        if (candidates.isEmpty()) return
        candGridExpanded = !candGridExpanded
        updateKeyboardVisibility()
        renderCandidates()
    }

    private fun handleBackspace() {
        if (candGridExpanded) {
            candGridExpanded = false
            updateKeyboardVisibility()
        }
        if (t9Mode) {
            if (t9Digits.isNotEmpty()) {
                if (t9LockedPinyin.isNotEmpty() && t9LockedLen >= t9Digits.length) {
                    t9LockedPinyin = ""
                    t9LockedLen = 0
                } else {
                    t9Digits = t9Digits.dropLast(1)
                }
                t9Selected = 0
                t9FilterSelected = t9LockedLen > 0
                t9Pinyins = emptyList()
                if (t9Digits.isEmpty()) {
                    t9LockedPinyin = ""
                    t9LockedLen = 0
                    t9FilterSelected = false
                    coinedPinyin = ""
                    coinedWord = ""
                }
                updateComposingText()
                requestQuery()
            } else {
                coinedPinyin = ""
                coinedWord = ""
                deleteOneChar()
            }
            return
        }
        if (preedit.isNotEmpty()) {
            preedit = preedit.dropLast(1)
            if (preedit.isEmpty()) {
                candidates = emptyList()
                coinedPinyin = ""
                coinedWord = ""
                queryPending = false
                queryGen++
            }
            updateSubToolUi()
            updateComposingText()
            if (preedit.isNotEmpty()) {
                requestQuery()
            } else {
                renderCandidates()
                renderPinyinStrip()
            }
            return
        }
        coinedPinyin = ""
        coinedWord = ""
        deleteOneChar()
    }

    private fun deleteOneChar() {
        val now = SystemClock.elapsedRealtime()
        if (!lastCommitNegRecorded && lastCommitText.isNotEmpty() &&
            now - lastCommitTimeMs in 0..COMMIT_FEEDBACK_WINDOW_MS
        ) {
            lastCommitNegRecorded = true
            val py = lastCommitPinyin
            val word = lastCommitText
            runBackground { EngineBridge.recordNegative(py, word) }
        }
        if (lastPunctType.isNotEmpty() && now - lastPunctTimeMs in 0..COMMIT_FEEDBACK_WINDOW_MS) {
            val ptype = lastPunctType
            val pkg = lastPunctAppId
            lastPunctType = ""
            runBackground { EngineBridge.recordPuncAction(pkg, ptype, "remove") }
        }
        try {
            currentInputConnection?.deleteSurroundingTextInCodePoints(1, 0)
        } catch (_: Throwable) {
        }
    }

    private fun punctTypeOf(s: String): String? = when (s) {
        "。" -> "period"
        "！" -> "exclamation"
        "？" -> "question"
        else -> null
    }

    private fun trackPunctCommit(text: String) {
        val ptype = punctTypeOf(text) ?: return
        val now = SystemClock.elapsedRealtime()
        val pkg = currentInputEditorInfo?.packageName ?: "default"
        lastPunctType = ptype
        lastPunctAppId = pkg
        lastPunctTimeMs = now
        if (lastCommitText.isNotEmpty() && now - lastCommitTimeMs in 0..COMMIT_FEEDBACK_WINDOW_MS) {
            runBackground { EngineBridge.recordPuncAction(pkg, ptype, "add") }
        }
    }

    private fun onToggleMode() {
        if (cnMode) {
            if (isComposing()) commitRawComposition()
            cnMode = false
            if (t9Mode) {
                returnToT9OnCn = true
                t9Mode = false
            }
        } else {
            cnMode = true
            enShiftState = 0
            if (returnToT9OnCn) {
                t9Mode = true
                returnToT9OnCn = false
            }
        }
        candGridExpanded = false
        symbolKeypadVisible = false
        emojiPanelVisible = false
        updateModeUi()
        updateLayoutUi()
        updateLetterCaseUi()
        updateSubToolUi()
        updateKeyboardVisibility()
        renderCandidates()
    }

    private fun onToggleLayout() {
        clearComposition(resetNative = true)
        t9FilterSelected = false
        t9LockedPinyin = ""
        t9LockedLen = 0
        returnToT9OnCn = false
        t9Mode = !t9Mode
        symbolKeypadVisible = false
        candGridExpanded = false
        enShiftState = 0
        updateLayoutUi()
        updateLetterCaseUi()
        updateSubToolUi()
        updateKeyboardVisibility()
        renderCandidates()
    }

    private fun onToggleSymbols() {
        if (isComposing()) {
            clearComposition(resetNative = true)
            return
        }
        candGridExpanded = false
        symbolKeypadVisible = !symbolKeypadVisible
        updateKeyboardVisibility()
    }

    private fun startVu(kind: Char) {
        clearComposition(resetNative = true)
        cnMode = true
        t9Mode = false
        candGridExpanded = false
        symbolKeypadVisible = kind == 'v'
        preedit = kind.toString()
        updateModeUi()
        updateLayoutUi()
        updateSubToolUi()
        updateKeyboardVisibility()
        updateComposingText()
        requestQuery()
    }

    private fun t9CommitPinyin(consumed: Int): String = when {
        t9LockedPinyin.isEmpty() -> t9Digits
        t9LockedLen == t9Digits.length -> t9LockedPinyin
        consumed == 0 -> {
            val remLen = t9Digits.length - t9LockedLen
            val topRem = t9Pinyins.firstOrNull()?.takeIf { it.length == remLen }
            if (topRem != null) t9LockedPinyin + "'" + topRem else t9LockedPinyin
        }
        else -> t9LockedPinyin
    }

    // Engine `consumed` is a raw offset into the queried pinyin (apostrophes
    // included); T9 commit paths count digits, one per pinyin letter.
    private fun t9ConsumedFromPinyin(queryPinyin: String, rawConsumed: Int, maxDigits: Int): Int =
        if (rawConsumed in 1 until queryPinyin.length)
            queryPinyin.substring(0, rawConsumed).replace("'", "").length.coerceAtMost(maxDigits)
        else 0

    private fun commitCandidate(index: Int, allowPartial: Boolean = true) {
        if (index !in candidates.indices) return
        val cand = candidates[index]
        val text = cand.text
        if (candGridExpanded) {
            candGridExpanded = false
            updateKeyboardVisibility()
        }
        if (t9Mode) {
            if (allowPartial && cand.consumed in 1 until t9Digits.length) {
                val segPy = if (t9LockedPinyin.isNotEmpty() && cand.consumed <= t9LockedLen) {
                    t9LockedPinyin.take(cand.consumed)
                } else {
                    t9Digits.substring(0, cand.consumed)
                }
                val remDigits = t9Digits.substring(cand.consumed)
                if (remDigits.isNotEmpty()) {
                    try {
                        currentInputConnection?.commitText(text, 1)
                    } catch (_: Throwable) {
                    }
                    composingText = ""
                    coinedPinyin += segPy
                    coinedWord += text
                    t9Digits = remDigits
                    t9Selected = 0
                    t9FilterSelected = false
                    t9Pinyins = emptyList()
                    t9LockedPinyin = ""
                    t9LockedLen = 0
                    updateComposingText()
                    requestQuery()
                    return
                }
            }
            val py = t9CommitPinyin(cand.consumed)
            doCommit(text, py, learn = true)
            return
        }
        val learn = !isVuActive() && preedit.isNotEmpty()
        if (allowPartial && learn && cand.consumed in 1 until preedit.length) {
            val segPy = preedit.substring(0, cand.consumed).replace("'", "")
            val rem = preedit.substring(cand.consumed).trimStart('\'')
            if (rem.isNotEmpty()) {
                try {
                    currentInputConnection?.commitText(text, 1)
                } catch (_: Throwable) {
                }
                composingText = ""
                coinedPinyin += segPy
                coinedWord += text
                preedit = rem
                updateSubToolUi()
                updateComposingText()
                requestQuery()
                return
            }
        }
        doCommit(text, preedit, learn)
    }

    private fun commitRawComposition() {
        val text = displayPreedit()
        if (text.isEmpty()) return
        coinedPinyin = ""
        coinedWord = ""
        doCommit(text, "", learn = false)
    }

    private fun commitCompositionTop() {
        if (isComposing()) {
            if (candidates.isNotEmpty()) {
                val fullIdx = candidates.indexOfFirst { it.consumed == 0 }
                commitCandidate(if (fullIdx >= 0) fullIdx else 0, allowPartial = false)
            } else {
                commitRawComposition()
            }
        } else if (composingText.isNotEmpty()) {
            preedit = ""
            t9Digits = ""
            t9Pinyins = emptyList()
            t9Selected = 0
            t9FilterSelected = false
            t9LockedPinyin = ""
            t9LockedLen = 0
            candidates = emptyList()
            coinedPinyin = ""
            coinedWord = ""
            candGridExpanded = false
            queryPending = false
            queryGen++
            updateSubToolUi()
            updateKeyboardVisibility()
            updateComposingText()
            renderCandidates()
            renderPinyinStrip()
        }
    }

    private fun doCommit(text: String, pinyin: String, learn: Boolean) {
        if (text.isEmpty()) return
        queryGen++
        queryPending = false
        val prevCoinedPy = coinedPinyin
        val prevCoinedWord = coinedWord
        coinedPinyin = ""
        coinedWord = ""
        candGridExpanded = false
        try {
            currentInputConnection?.commitText(text, 1)
        } catch (_: Throwable) {
        }
        composingText = ""
        preedit = ""
        t9Digits = ""
        t9Pinyins = emptyList()
        t9Selected = 0
        t9FilterSelected = false
        t9LockedPinyin = ""
        t9LockedLen = 0
        candidates = emptyList()
        updateSubToolUi()
        updateKeyboardVisibility()
        renderCandidates()
        renderPinyinStrip()
        updateSymbolKeysUi()
        if (learn && pinyin.isNotEmpty()) {
            lastCommitPinyin = pinyin
            lastCommitText = text
            lastCommitTimeMs = SystemClock.elapsedRealtime()
            lastCommitNegRecorded = false
            lastPunctType = ""
            val cleanSeg = pinyin.replace("'", "")
            val fullPhrase = prevCoinedWord + text
            val fullKey = if (prevCoinedWord.isNotEmpty() && fullPhrase.length >= 2) {
                val joined = prevCoinedPy + cleanSeg
                val sameKind = joined.all { it in 'a'..'z' } || joined.all { it in '2'..'9' }
                if (sameKind) joined else ""
            } else {
                ""
            }
            runBackground {
                EngineBridge.commit(pinyin, text)
                if (fullKey.isNotEmpty()) {
                    EngineBridge.commit(fullKey, fullPhrase)
                }
            }
        }
    }

    private fun insertRaw(text: String) {
        if (text.isEmpty()) return
        trackPunctCommit(text)
        try {
            currentInputConnection?.commitText(text, 1)
        } catch (_: Throwable) {
        }
    }

    private fun clearComposition(resetNative: Boolean) {
        if (isComposing() || composingText.isNotEmpty() || candGridExpanded) {
            preedit = ""
            t9Digits = ""
            t9Pinyins = emptyList()
            t9Selected = 0
            t9FilterSelected = false
            t9LockedPinyin = ""
            t9LockedLen = 0
            candidates = emptyList()
            coinedPinyin = ""
            coinedWord = ""
            candGridExpanded = false
            queryPending = false
            queryGen++
            updateSubToolUi()
            updateKeyboardVisibility()
            updateComposingText()
            renderCandidates()
            renderPinyinStrip()
        }
        if (resetNative) {
            lastCommitText = ""
            lastPunctType = ""
            runBackground { EngineBridge.reset() }
        }
        EngineBridge.setMemoryPolicy(config.memoryHalfLifeDays, config.memoryMinCount)
    }

    // ---- UI wiring ---------------------------------------------------------

    private fun wireKeys(view: View) {
        if (view is ViewGroup) {
            for (i in 0 until view.childCount) wireKeys(view.getChildAt(i))
        }
        val tag = view.tag as? String ?: return
        if (view is TextView) {
            when {
                tag == "mode" -> modeKeys.add(view)
                tag == "symbols" && !view.text.toString().equals("abc", ignoreCase = true) -> {
                    symbolKeys.add(view to view.text.toString())
                    if (view.text.contains('\n')) allT9Keys.add(view) else allSpecialKeys.add(view)
                }
                tag.startsWith("letter:") && tag.length > 7 -> {
                    letterKeys.add(view to tag[7])
                    allNormalKeys.add(view)
                }
                tag.startsWith("numrow:") && tag.length > 7 -> allNumRowKeys.add(view)
                tag.startsWith("digit:") && tag.length > 6 -> {
                    // T9 digits live in keyboard9; symbol keypad digits are flat single-digit labels
                    if (view.text.contains('\n')) allT9Keys.add(view) else allNormalKeys.add(view)
                }
                tag.startsWith("punct:") || tag.startsWith("lit:") || tag.startsWith("quote:") ->
                    allSymbolKeys.add(view)
                tag == "enter" || (tag == "space" && !view.text.contains("0")) ->
                    allAccentKeys.add(view)
                tag == "backspace" || tag == "symbols" || tag == "space" ||
                    tag == "vu:v" || tag == "vu:u" -> {
                    if (view.id != R.id.btnVuV && view.id != R.id.btnVuU) {
                        allSpecialKeys.add(view)
                    }
                }
            }
            when {
                tag.startsWith("letter:") && tag.length > 7 ->
                    attachPopupAndHaptic(view, tag)
                tag.startsWith("digit:") && tag.length > 6 && view.text.contains('\n') ->
                    attachT9SwipeDigit(view, tag[6])
                tag == "space" && view.text.contains("0") ->
                    attachT9SwipeSpace(view)
                tag == "symbols" && view.text.contains('\n') ->
                    attachT9SymbolKey(view)
                tag != "backspace" -> view.setOnClickListener {
                    performKeyHaptic(it)
                    onKeyTag(tag)
                }
            }
        } else {
            view.setOnClickListener {
                performKeyHaptic(it)
                onKeyTag(tag)
            }
        }
        if (tag == "backspace") attachBackspaceRepeat(view)
    }

    @SuppressLint("ClickableViewAccessibility")
    private fun attachT9SwipeDigit(view: TextView, digit: Char) {
        var downX = 0f
        var downY = 0f
        view.setOnTouchListener { v, event ->
            when (event.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    v.isPressed = true
                    downX = event.rawX
                    downY = event.rawY
                    performKeyHaptic(v)
                    true
                }
                MotionEvent.ACTION_UP -> {
                    v.isPressed = false
                    val dx = event.rawX - downX
                    val dy = event.rawY - downY
                    val dir = resolveSwipeDir(dx, dy, dp(24).toFloat())
                    val binding = if (dir != null) {
                        config.keyBindings["digit:$digit"]?.get(dir).orEmpty()
                    } else ""
                    val handled = binding.isNotEmpty() && executeSwipeAction(binding, v)
                    if (!handled) {
                        if (dy < -dp(24) && config.showQuickDigitsOnSwipe) {
                            commitCompositionTop()
                            insertRaw(digit.toString())
                        } else {
                            onDigit(digit)
                        }
                    }
                    true
                }
                MotionEvent.ACTION_CANCEL -> {
                    v.isPressed = false
                    true
                }
                else -> false
            }
        }
    }

    @SuppressLint("ClickableViewAccessibility")
    private fun attachT9SwipeSpace(view: TextView) {
        var downX = 0f
        var downY = 0f
        view.setOnTouchListener { v, event ->
            when (event.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    v.isPressed = true
                    downX = event.rawX
                    downY = event.rawY
                    performKeyHaptic(v)
                    true
                }
                MotionEvent.ACTION_UP -> {
                    v.isPressed = false
                    val dx = event.rawX - downX
                    val dy = event.rawY - downY
                    val dir = resolveSwipeDir(dx, dy, dp(24).toFloat())
                    val binding = if (dir != null) {
                        config.keyBindings["space"]?.get(dir).orEmpty()
                    } else ""
                    val handled = binding.isNotEmpty() && executeSwipeAction(binding, v)
                    if (!handled) {
                        if (dy < -dp(24) && config.showQuickDigitsOnSwipe) {
                            commitCompositionTop()
                            insertRaw("0")
                        } else {
                            onSpace()
                        }
                    }
                    true
                }
                MotionEvent.ACTION_CANCEL -> {
                    v.isPressed = false
                    true
                }
                else -> false
            }
        }
    }

    @SuppressLint("ClickableViewAccessibility")
    private fun attachT9SymbolKey(view: TextView) {
        var downX = 0f
        var downY = 0f
        var popupActive = false
        val slop = dp(14).toFloat()
        view.setOnTouchListener { v, event ->
            when (event.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    v.isPressed = true
                    downX = event.rawX
                    downY = event.rawY
                    popupActive = false
                    punctActiveIndex = -1
                    performKeyHaptic(v)
                    if (!isComposing()) {
                        val r = Runnable {
                            if (!popupActive) {
                                popupActive = true
                                showQuickPunctPopup(v)
                                updateQuickPunctSelection(downX)
                            }
                        }
                        showPunctRunnable = r
                        mainHandler.postDelayed(r, 190L)
                    }
                    true
                }
                MotionEvent.ACTION_MOVE -> {
                    val dx = event.rawX - downX
                    val dy = event.rawY - downY
                    if (!isComposing() && !popupActive) {
                        // Zero-delay flick: dragging horizontally/diagonally immediately pops up
                        // the quick-pick bar and tracks the user's finger without waiting 190ms!
                        val isPureUp = dy < -dp(24) && kotlin.math.abs(dx) < dp(18)
                        if (!isPureUp && (dx > slop || (kotlin.math.abs(dx) > slop && dy < slop))) {
                            cancelPunctHold()
                            popupActive = true
                            showQuickPunctPopup(v)
                            updateQuickPunctSelection(event.rawX)
                        }
                    } else if (popupActive) {
                        updateQuickPunctSelection(event.rawX)
                    }
                    true
                }
                MotionEvent.ACTION_UP -> {
                    v.isPressed = false
                    cancelPunctHold()
                    if (popupActive) {
                        val idx = punctActiveIndex
                        if (idx in quickPuncts.indices) {
                            insertRaw(quickPuncts[idx])
                        }
                        // Briefly flash the popup so the user gets crisp visual confirmation.
                        mainHandler.postDelayed({ dismissQuickPunctPopup() }, 90L)
                    } else if (event.rawY - downY < -dp(24) && !isComposing()) {
                        insertRaw("1")
                    } else {
                        onToggleSymbols()
                    }
                    true
                }
                MotionEvent.ACTION_CANCEL -> {
                    v.isPressed = false
                    cancelPunctHold()
                    dismissQuickPunctPopup()
                    true
                }
                else -> false
            }
        }
    }

    private fun cancelPunctHold() {
        showPunctRunnable?.let { mainHandler.removeCallbacks(it) }
        showPunctRunnable = null
    }

    private fun showQuickPunctPopup(anchor: View) {
        val d = resources.displayMetrics.density
        val bar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(6), dp(6), dp(6), dp(6))
            background = KeyboardDrawables.makePopupDrawable(d, config)
        }
        punctChips.clear()
        for (sym in quickPuncts) {
            val tv = TextView(this).apply {
                text = sym
                textSize = 20f
                gravity = Gravity.CENTER
                setTextColor(config.textPrimary)
                setPadding(dp(11), dp(6), dp(11), dp(6))
            }
            punctChips.add(tv)
            bar.addView(
                tv,
                LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.WRAP_CONTENT,
                    LinearLayout.LayoutParams.WRAP_CONTENT
                ).apply { setMargins(dp(2), 0, dp(2), 0) }
            )
        }
        bar.measure(View.MeasureSpec.UNSPECIFIED, View.MeasureSpec.UNSPECIFIED)
        val pw = bar.measuredWidth
        val ph = bar.measuredHeight
        val anchorLoc = IntArray(2)
        anchor.getLocationOnScreen(anchorLoc)
        punctPopupLeft = anchorLoc[0].toFloat()
        punctPopupWidth = pw.coerceAtLeast(1).toFloat()
        val popup = PopupWindow(bar, pw, ph, false).apply {
            isTouchable = false
            isClippingEnabled = false
        }
        punctPopup = popup
        runCatching {
            popup.showAsDropDown(anchor, 0, -(anchor.height + ph + dp(6)))
        }
    }

    private fun updateQuickPunctSelection(rawX: Float) {
        if (punctChips.isEmpty()) return
        // Compute directly from measured popup geometry so the very first frame never suffers
        // from unlaid-out child views returning [0, 0] / width=0 (which previously snapped to last).
        val rel = ((rawX - punctPopupLeft) / punctPopupWidth).coerceIn(0f, 0.9999f)
        val best = (rel * punctChips.size).toInt().coerceIn(0, punctChips.size - 1)
        if (best != punctActiveIndex) {
            punctActiveIndex = best
            val d = resources.displayMetrics.density
            for (i in punctChips.indices) {
                val active = i == best
                punctChips[i].setTextColor(if (active) Color.WHITE else config.textPrimary)
                punctChips[i].background = if (active) {
                    KeyboardDrawables.makePillDrawable(d, config, config.accentColor, null, 8f)
                } else {
                    null
                }
            }
        }
    }

    private fun dismissQuickPunctPopup() {
        runCatching { punctPopup?.dismiss() }
        punctPopup = null
        punctChips.clear()
        punctActiveIndex = -1
    }

    @SuppressLint("ClickableViewAccessibility")
    private fun attachPopupAndHaptic(view: TextView, tag: String) {
        var downX = 0f
        var downY = 0f
        view.setOnTouchListener { v, event ->
            when (event.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    v.isPressed = true
                    downX = event.rawX
                    downY = event.rawY
                    performKeyHaptic(v)
                    if (config.popupPreview) showKeyPopup(v, (v as TextView).text.toString())
                    true
                }
                MotionEvent.ACTION_UP -> {
                    v.isPressed = false
                    val dir = resolveSwipeDir(event.rawX - downX, event.rawY - downY, dp(24).toFloat())
                    val binding = if (dir != null) config.keyBindings[tag]?.get(dir).orEmpty() else ""
                    val handled = binding.isNotEmpty() && executeSwipeAction(binding, v)
                    if (!handled) {
                        scheduleDismissPopup()
                        onKeyTag(tag)
                    }
                    true
                }
                MotionEvent.ACTION_CANCEL -> {
                    v.isPressed = false
                    scheduleDismissPopup()
                    true
                }
                else -> false
            }
        }
    }

    private fun showKeyPopup(anchor: View, label: String) {
        mainHandler.removeCallbacks(dismissPopupRunnable)
        val density = resources.displayMetrics.density
        val popup = keyPopup ?: run {
            val tv = TextView(this).apply {
                gravity = Gravity.CENTER
                textSize = 24f
                includeFontPadding = false
            }
            keyPopupText = tv
            PopupWindow(tv, dp(48), dp(54), false).apply {
                isTouchable = false
                isClippingEnabled = false
                keyPopup = this
            }
        }
        val tv = keyPopupText ?: return
        tv.text = label
        tv.textSize = when {
            label.length <= 1 -> 24f
            label.length <= 2 -> 19f
            label.length <= 4 -> 14f
            else -> 11f
        }
        tv.setTextColor(config.textPrimary)
        tv.background = KeyboardDrawables.makePopupDrawable(density, config)
        val xOff = (anchor.width - dp(48)) / 2
        val yOff = -(anchor.height + dp(60))
        runCatching {
            if (popup.isShowing) {
                popup.update(anchor, xOff, yOff, dp(48), dp(54))
            } else {
                popup.showAsDropDown(anchor, xOff, yOff)
            }
        }
    }

    private fun scheduleDismissPopup() {
        mainHandler.removeCallbacks(dismissPopupRunnable)
        mainHandler.postDelayed(dismissPopupRunnable, 65L)
    }

    private fun performKeyHaptic(view: View) {
        if (config.soundEnabled) {
            runCatching {
                val am = getSystemService(Context.AUDIO_SERVICE) as? AudioManager
                am?.playSoundEffect(SoundEffectConstants.CLICK)
            }
        }
        val level = config.hapticStrength
        if (level <= 0) return
        val ms = when (level) {
            1 -> 12L
            2 -> 24L
            else -> 40L
        }
        val amp = when (level) {
            1 -> 70
            2 -> 140
            else -> 230
        }
        var vibrated = false
        runCatching {
            val vibrator: Vibrator? = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                (getSystemService(Context.VIBRATOR_MANAGER_SERVICE) as? VibratorManager)?.defaultVibrator
            } else {
                @Suppress("DEPRECATION")
                getSystemService(Context.VIBRATOR_SERVICE) as? Vibrator
            }
            if (vibrator != null && vibrator.hasVibrator()) {
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                    vibrator.vibrate(VibrationEffect.createOneShot(ms, amp))
                } else {
                    @Suppress("DEPRECATION")
                    vibrator.vibrate(ms)
                }
                vibrated = true
            }
        }
        if (!vibrated) {
            view.performHapticFeedback(
                HapticFeedbackConstants.KEYBOARD_TAP,
                HapticFeedbackConstants.FLAG_IGNORE_VIEW_SETTING
            )
        }
    }

    private fun onKeyTag(tag: String) {
        when {
            tag.startsWith("letter:") && tag.length > 7 -> onLetter(tag[7])
            tag.startsWith("numrow:") && tag.length > 7 -> {
                commitCompositionTop()
                insertRaw(tag.substring(7))
            }
            tag.startsWith("digit:") && tag.length > 6 -> onDigit(tag[6])
            tag.startsWith("punct:") && tag.length > 6 -> onPunctKey(tag[6])
            tag.startsWith("lit:") && tag.length > 4 -> onLiteral(tag.substring(4))
            tag.startsWith("quote:") && tag.length > 6 -> onQuote(tag[6])
            tag == "vu:v" -> startVu('v')
            tag == "vu:u" -> startVu('u')
            tag == "space" -> onSpace()
            tag == "enter" -> onEnter()
            tag == "mode" -> onToggleMode()
            tag == "symbols" -> onToggleSymbols()
            tag == "backspace" -> handleBackspace()
        }
    }

    private fun resolveSwipeDir(dx: Float, dy: Float, thresholdPx: Float): String? {
        val ax = kotlin.math.abs(dx)
        val ay = kotlin.math.abs(dy)
        if (maxOf(ax, ay) < thresholdPx) return null
        return if (ax > ay) {
            if (dx > 0f) "right" else "left"
        } else {
            if (dy > 0f) "down" else "up"
        }
    }

    private fun executeSwipeAction(action: String, anchor: View): Boolean {
        val label: String
        when {
            action.startsWith("text:") -> {
                val text = action.substring(5)
                if (text.isEmpty()) return false
                commitCompositionTop()
                insertRaw(text)
                label = if (text.length <= 4) text else text.take(3) + "…"
            }
            action == "act:clear" -> {
                clearComposition(resetNative = true)
                label = "重输"
            }
            action == "act:symbols" -> {
                onToggleSymbols()
                label = "符号"
            }
            action == "act:emoji" -> {
                toggleEmojiPanel()
                label = "表情"
            }
            action == "act:mode" -> {
                onToggleMode()
                label = "中/En"
            }
            action == "act:layout" -> {
                onToggleLayout()
                label = "9/26键"
            }
            action == "act:backspace" -> {
                handleBackspace()
                label = "⌫"
            }
            action == "act:enter" -> {
                onEnter()
                label = "⏎"
            }
            else -> return false
        }
        if (config.popupPreview) showKeyPopup(anchor, label)
        scheduleDismissPopup()
        return true
    }

    @SuppressLint("ClickableViewAccessibility")
    private fun attachBackspaceRepeat(view: View) {
        view.setOnTouchListener { v, event ->
            when (event.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    v.isPressed = true
                    performKeyHaptic(v)
                    cancelBackspaceRepeat()
                    handleBackspace()
                    val r = object : Runnable {
                        override fun run() {
                            handleBackspace()
                            mainHandler.postDelayed(this, BACKSPACE_REPEAT_INTERVAL_MS)
                        }
                    }
                    backspaceRepeat = r
                    mainHandler.postDelayed(r, BACKSPACE_REPEAT_DELAY_MS)
                    true
                }
                MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                    v.isPressed = false
                    cancelBackspaceRepeat()
                    true
                }
                else -> true
            }
        }
    }

    private fun cancelBackspaceRepeat() {
        backspaceRepeat?.let { mainHandler.removeCallbacks(it) }
        backspaceRepeat = null
    }

    private fun applyConfig(cfg: KeyboardConfig) {
        config = cfg
        if (!viewReady) return
        val d = resources.displayMetrics.density
        val gapPx = dp(cfg.keyGapDp)

        window?.window?.setBackgroundDrawable(ColorDrawable(cfg.bgColor))
        rootView.setBackgroundColor(cfg.bgColor)
        toolbarRow.setBackgroundColor(cfg.bgColor)
        candGridScroll.setBackgroundColor(cfg.bgColor)

        val extraNumH = if (cfg.showNumberRow && !t9Mode) dp(34) else 0
        keyboardFrame.layoutParams = keyboardFrame.layoutParams.apply {
            height = dp(cfg.keyboardHeightDp) + extraNumH
        }
        numberRow.visibility = if (cfg.showNumberRow) View.VISIBLE else View.GONE

        btnLayout.visibility = if (cfg.showLayoutBtn) View.VISIBLE else View.GONE
        btnVuV.visibility = if (cfg.showVuButtons && !t9Mode) View.VISIBLE else View.GONE
        btnVuU.visibility = if (cfg.showVuButtons && !t9Mode) View.VISIBLE else View.GONE

        val tbStroke = if (cfg.keyStyle == KeyboardConfig.STYLE_OUTLINED) cfg.borderColor else null
        for (tb in listOf(btnLayout, btnImeSwitch, btnVuV, btnVuU, btnExpand, btnEmojiSearch, btnEmojiClose)) {
            tb.background = KeyboardDrawables.makePillDrawable(d, cfg, cfg.keySpecialColor, tbStroke)
            tb.setTextColor(cfg.textSecondary)
        }
        emojiPanel.setBackgroundColor(cfg.bgColor)
        quickPuncts = if (cfg.quickPuncts.size == 6) cfg.quickPuncts else KeyboardConfig.DEFAULT_QUICK_PUNCTS
        EngineBridge.setMemoryPolicy(cfg.memoryHalfLifeDays, cfg.memoryMinCount)
        EngineBridge.setFuzzyFlags(cfg.fuzzyFlags)

        val applyGap = { v: View ->
            (v.layoutParams as? ViewGroup.MarginLayoutParams)?.let { lp ->
                lp.setMargins(gapPx, gapPx, gapPx, gapPx)
                v.layoutParams = lp
            }
        }

        for (tv in allNormalKeys) {
            tv.background = KeyboardDrawables.makeKeyDrawable(d, cfg, cfg.keyColor)
            tv.setTextColor(cfg.textPrimary)
            tv.textSize = cfg.keyTextSizeSp.toFloat()
            applyGap(tv)
        }
        for (tv in allNumRowKeys) {
            tv.background = KeyboardDrawables.makeKeyDrawable(d, cfg, cfg.keyColor)
            tv.setTextColor(cfg.textPrimary)
            tv.textSize = maxOf(14f, cfg.keyTextSizeSp - 4f)
            applyGap(tv)
        }
        for (tv in allT9Keys) {
            tv.background = KeyboardDrawables.makeKeyDrawable(d, cfg, cfg.keyColor)
            tv.setTextColor(cfg.textPrimary)
            tv.textSize = maxOf(13f, cfg.keyTextSizeSp - 4f)
            applyGap(tv)
        }
        for (tv in allSymbolKeys) {
            tv.background = KeyboardDrawables.makeKeyDrawable(d, cfg, cfg.keyColor)
            tv.setTextColor(cfg.textPrimary)
            tv.textSize = maxOf(15f, cfg.keyTextSizeSp - 2f)
            applyGap(tv)
        }
        for (tv in allSpecialKeys) {
            tv.background = KeyboardDrawables.makeKeyDrawable(d, cfg, cfg.keySpecialColor)
            tv.setTextColor(cfg.textSecondary)
            applyGap(tv)
        }
        for (tv in allAccentKeys) {
            tv.background = KeyboardDrawables.makeKeyDrawable(d, cfg, cfg.accentColor)
            tv.setTextColor(Color.WHITE)
            applyGap(tv)
        }
        for (tv in modeKeys) applyGap(tv)

        leftPinyinScroll.background = KeyboardDrawables.makePillDrawable(
            d, cfg, cfg.keySpecialColor, tbStroke, radiusDp = minOf(cfg.cornerRadiusDp.toFloat(), 8f)
        )

        updateModeUi()
        updateLayoutUi()
        updateLetterCaseUi()
        updateSubToolUi()
        updateKeyboardVisibility()
        renderCandidates()
        renderPinyinStrip()
        updateSymbolKeysUi()
    }

    private fun updateModeUi() {
        val d = resources.displayMetrics.density
        for (v in modeKeys) {
            v.text = if (cnMode) "中" else "En"
            v.background = KeyboardDrawables.makeKeyDrawable(
                d, config, if (cnMode) config.accentColor else config.keySpecialColor
            )
            v.setTextColor(if (cnMode) Color.WHITE else config.textSecondary)
        }
    }

    private fun updateLayoutUi() {
        btnLayout.text = if (t9Mode) "26键" else "9键"
        if (viewReady) {
            val extraNumH = if (config.showNumberRow && !t9Mode) dp(34) else 0
            keyboardFrame.layoutParams = keyboardFrame.layoutParams.apply {
                height = dp(config.keyboardHeightDp) + extraNumH
            }
        }
    }

    private fun updateLetterCaseUi() {
        if (!viewReady) return
        val upper = !cnMode && enShiftState > 0
        for ((tv, base) in letterKeys) {
            tv.text = (if (upper) base.uppercaseChar() else base).toString()
        }
    }

    private fun updateSubToolUi() {
        if (!viewReady) return
        val d = resources.displayMetrics.density
        val stroke = if (config.keyStyle == KeyboardConfig.STYLE_OUTLINED) config.borderColor else null
        if (emojiSearchActive) {
            btnSubTool.visibility = View.VISIBLE
            btnSubTool.text = "退出表情"
            btnSubTool.background = KeyboardDrawables.makePillDrawable(
                d, config, config.accentColor, stroke
            )
            btnSubTool.setTextColor(Color.WHITE)
        } else if (!cnMode && !t9Mode) {
            btnSubTool.visibility = View.VISIBLE
            btnSubTool.text = if (enShiftState == 2) "⇪" else "⇧"
            btnSubTool.background = KeyboardDrawables.makePillDrawable(
                d, config, if (enShiftState > 0) config.accentColor else config.keySpecialColor, stroke
            )
            btnSubTool.setTextColor(if (enShiftState > 0) Color.WHITE else config.textSecondary)
        } else if (cnMode && !t9Mode && preedit.isNotEmpty() && !isVuActive()) {
            btnSubTool.visibility = View.VISIBLE
            btnSubTool.text = "分词"
            btnSubTool.background = KeyboardDrawables.makePillDrawable(
                d, config, config.keySpecialColor, stroke
            )
            btnSubTool.setTextColor(config.textSecondary)
        } else {
            btnSubTool.visibility = View.GONE
        }
    }

    private fun updateKeyboardVisibility() {
        if (!viewReady) return
        if (emojiPanelVisible) {
            keyboard26.visibility = View.GONE
            keyboard9Container.visibility = View.GONE
            keypadSymbol.visibility = View.GONE
            candGridScroll.visibility = View.GONE
            emojiPanel.visibility = View.VISIBLE
            renderEmojiPanel()
        } else if (candGridExpanded && candidates.isNotEmpty()) {
            emojiPanel.visibility = View.GONE
            keyboard26.visibility = View.GONE
            keyboard9Container.visibility = View.GONE
            keypadSymbol.visibility = View.GONE
            candGridScroll.visibility = View.VISIBLE
        } else {
            emojiPanel.visibility = View.GONE
            candGridScroll.visibility = View.GONE
            keyboard26.visibility = if (!t9Mode && !symbolKeypadVisible) View.VISIBLE else View.GONE
            keyboard9Container.visibility =
                if (t9Mode && !symbolKeypadVisible) View.VISIBLE else View.GONE
            keypadSymbol.visibility = if (symbolKeypadVisible) View.VISIBLE else View.GONE
        }
        renderPinyinStrip()
    }

    private fun toggleEmojiPanel() {
        candGridExpanded = false
        symbolKeypadVisible = false
        emojiSearchActive = false
        emojiPanelVisible = !emojiPanelVisible
        updateKeyboardVisibility()
    }

    private fun renderEmojiPanel() {
        val d = resources.displayMetrics.density
        val stroke = if (config.keyStyle == KeyboardConfig.STYLE_OUTLINED) config.borderColor else null
        emojiCategoryBar.removeAllViews()
        for ((idx, pair) in emojiCategories.withIndex()) {
            val active = idx == emojiCategoryIndex
            val chip = TextView(this).apply {
                text = pair.first
                textSize = 12f
                gravity = Gravity.CENTER
                setPadding(dp(10), dp(4), dp(10), dp(4))
                setTextColor(if (active) Color.WHITE else config.textSecondary)
                background = KeyboardDrawables.makePillDrawable(
                    d, config, if (active) config.accentColor else config.keySpecialColor, stroke, 8f
                )
                setOnClickListener {
                    performKeyHaptic(it)
                    emojiCategoryIndex = idx
                    renderEmojiPanel()
                }
            }
            emojiCategoryBar.addView(
                chip,
                LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.WRAP_CONTENT,
                    LinearLayout.LayoutParams.MATCH_PARENT
                ).apply { setMargins(0, 0, dp(4), 0) }
            )
        }
        emojiGridContainer.removeAllViews()
        emojiGridScroll.scrollTo(0, 0)
        if (emojiCategoryIndex == emojiCategories.lastIndex) {
            val all = loadAllEmojis()
            if (all.isEmpty()) {
                addEmojiNotice("表情库准备中…")
                return
            }
            emojiAllShown = minOf(all.size, EMOJI_PAGE)
            addEmojiCells(all.subList(0, emojiAllShown), padLastRow = emojiAllShown == all.size)
            addEmojiLoadMoreRow(all.size)
        } else {
            val emojis = emojiCategories.getOrNull(emojiCategoryIndex)?.second ?: emptyList()
            addEmojiCells(emojis, padLastRow = true)
        }
    }

    private fun addEmojiCells(emojis: List<String>, padLastRow: Boolean) {
        val d = resources.displayMetrics.density
        val cols = 6
        var row: LinearLayout? = null
        var col = 0
        for (em in emojis) {
            if (row == null || col >= cols) {
                row = LinearLayout(this).apply {
                    orientation = LinearLayout.HORIZONTAL
                    layoutParams = LinearLayout.LayoutParams(
                        LinearLayout.LayoutParams.MATCH_PARENT,
                        dp(42)
                    )
                }
                emojiGridContainer.addView(row)
                col = 0
            }
            val tv = TextView(this).apply {
                text = em
                textSize = 24f
                gravity = Gravity.CENTER
                background = KeyboardDrawables.makePillDrawable(d, config, Color.TRANSPARENT, null, 8f)
                setOnClickListener {
                    performKeyHaptic(it)
                    insertRaw(em)
                }
            }
            row.addView(tv, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 1f))
            col++
        }
        if (padLastRow && row != null && col < cols) {
            row.addView(View(this), LinearLayout.LayoutParams(0, dp(42), (cols - col).toFloat()))
        }
    }

    private fun addEmojiNotice(text: String) {
        val tv = TextView(this).apply {
            this.text = text
            textSize = 13f
            gravity = Gravity.CENTER
            setTextColor(config.textSecondary)
            setPadding(dp(12), dp(16), dp(12), dp(16))
        }
        emojiGridContainer.addView(
            tv,
            LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT
            )
        )
    }

    private fun addEmojiLoadMoreRow(total: Int) {
        val remaining = total - emojiAllShown
        if (remaining <= 0) return
        val d = resources.displayMetrics.density
        val stroke = if (config.keyStyle == KeyboardConfig.STYLE_OUTLINED) config.borderColor else null
        val tv = TextView(this).apply {
            text = "加载更多（剩余 $remaining）"
            textSize = 13f
            gravity = Gravity.CENTER
            setTextColor(config.accentColor)
            background = KeyboardDrawables.makePillDrawable(d, config, config.keySpecialColor, stroke, 8f)
            setOnClickListener {
                performKeyHaptic(it)
                onEmojiLoadMore()
            }
        }
        emojiGridContainer.addView(
            tv,
            LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                dp(42)
            ).apply { setMargins(0, dp(4), 0, 0) }
        )
    }

    private fun onEmojiLoadMore() {
        val all = emojiAll ?: return
        if (emojiAllShown >= all.size) return
        if (emojiGridContainer.childCount > 0) {
            emojiGridContainer.removeViewAt(emojiGridContainer.childCount - 1)
        }
        val from = emojiAllShown
        emojiAllShown = minOf(all.size, from + EMOJI_PAGE)
        addEmojiCells(all.subList(from, emojiAllShown), padLastRow = emojiAllShown == all.size)
        addEmojiLoadMoreRow(all.size)
    }

    private fun loadAllEmojis(): List<String> {
        emojiAll?.let { return it }
        val list = EmojiCatalog.loadAll(ModelAssetManager.emojiFile(this).absolutePath)
        // Do not cache an empty result: the asset may still be extracting in the background.
        if (list.isNotEmpty()) emojiAll = list
        return list
    }

    private fun showCandidateActionPopup(anchor: View, cand: EngineCandidate) {
        runCatching { candActionPopup?.dismiss() }
        val d = resources.displayMetrics.density
        val bar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(8), dp(6), dp(8), dp(6))
            background = KeyboardDrawables.makePopupDrawable(d, config)
        }
        val activeKey = if (t9Mode) {
            t9CommitPinyin(cand.consumed)
        } else {
            preedit
        }
        val makeBtn = { label: String, color: Int, onClick: () -> Unit ->
            TextView(this).apply {
                text = label
                textSize = 13f
                setTextColor(color)
                setPadding(dp(10), dp(6), dp(10), dp(6))
                background = KeyboardDrawables.makePillDrawable(d, config, config.keySpecialColor, null, 6f)
                setOnClickListener {
                    performKeyHaptic(it)
                    runCatching { candActionPopup?.dismiss() }
                    candActionPopup = null
                    onClick()
                }
            }
        }
        bar.addView(
            makeBtn("★ 置顶「${cand.text.take(4)}」", config.accentColor) {
                if (activeKey.isNotEmpty()) {
                    runBackground { EngineBridge.pinWord(activeKey, cand.text, true) }
                    commitCandidate(candidates.indexOfFirst { it.text == cand.text }.coerceAtLeast(0))
                }
            },
            LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT,
                LinearLayout.LayoutParams.WRAP_CONTENT
            ).apply { setMargins(0, 0, dp(6), 0) }
        )
        bar.addView(
            makeBtn("忘掉", Color.parseColor("#FF6B6B")) {
                runBackground {
                    EngineBridge.forgetWord(cand.text)
                    mainHandler.post { if (isComposing()) requestQuery() }
                }
            },
            LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT,
                LinearLayout.LayoutParams.WRAP_CONTENT
            ).apply { setMargins(0, 0, dp(6), 0) }
        )
        bar.addView(makeBtn("取消", config.textSecondary) {})

        bar.measure(View.MeasureSpec.UNSPECIFIED, View.MeasureSpec.UNSPECIFIED)
        val popup = PopupWindow(bar, bar.measuredWidth, bar.measuredHeight, false).apply {
            isOutsideTouchable = true
            setBackgroundDrawable(ColorDrawable(Color.TRANSPARENT))
        }
        candActionPopup = popup
        runCatching {
            popup.showAsDropDown(anchor, 0, -(anchor.height + bar.measuredHeight + dp(6)))
        }
    }

    private fun renderCandidates() {
        if (!viewReady) return
        candidateBar.removeAllViews()
        candScroll.scrollTo(0, 0)
        val d = resources.displayMetrics.density
        if (candidates.isEmpty()) {
            btnExpand.visibility = View.GONE
            candGridContainer.removeAllViews()
            if (isComposing() && !queryPending && !ModelAssetManager.isReady) {
                val tv = TextView(this)
                tv.text = "引擎加载中…"
                tv.textSize = 13f
                tv.setTextColor(config.textSecondary)
                tv.setPadding(dp(12), dp(8), dp(12), dp(8))
                candidateBar.addView(tv)
            }
            return
        }
        btnExpand.visibility = if (candidates.size > 4) View.VISIBLE else View.GONE
        btnExpand.text = if (candGridExpanded) "▲" else "▼"
        val primaryStroke =
            if (config.keyStyle == KeyboardConfig.STYLE_OUTLINED) config.accentColor else null
        for (i in candidates.indices) {
            val tv = TextView(this)
            tv.text = candidates[i].text
            tv.textSize = config.candidateTextSizeSp.toFloat()
            tv.maxLines = 1
            tv.gravity = Gravity.CENTER
            tv.setPadding(dp(14), dp(6), dp(14), dp(6))
            tv.setTextColor(if (i == 0) config.textPrimary else config.textSecondary)
            tv.background = KeyboardDrawables.makePillDrawable(
                d, config,
                if (i == 0) config.candPrimaryBgColor else config.candBgColor,
                if (i == 0) primaryStroke else null
            )
            tv.setOnClickListener {
                performKeyHaptic(it)
                commitCandidate(i)
            }
            tv.setOnLongClickListener {
                performKeyHaptic(it)
                showCandidateActionPopup(it, candidates[i])
                true
            }
            val lp = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT,
                LinearLayout.LayoutParams.WRAP_CONTENT
            )
            lp.gravity = Gravity.CENTER_VERTICAL
            lp.setMargins(0, 0, dp(6), 0)
            candidateBar.addView(tv, lp)
        }
        if (candGridExpanded) renderCandidateGrid()
    }

    private fun renderCandidateGrid() {
        candGridContainer.removeAllViews()
        candGridScroll.scrollTo(0, 0)
        val d = resources.displayMetrics.density
        val cols = config.gridColumns.coerceIn(3, 5)
        val primaryStroke =
            if (config.keyStyle == KeyboardConfig.STYLE_OUTLINED) config.accentColor else null
        var row: LinearLayout? = null
        var colUsed = 0
        for (i in candidates.indices) {
            val text = candidates[i].text
            val span = when {
                text.length >= 6 -> cols
                text.length >= 3 -> minOf(2, cols)
                else -> 1
            }
            if (row == null || colUsed + span > cols) {
                if (row != null && colUsed < cols) {
                    val filler = View(this)
                    row.addView(
                        filler,
                        LinearLayout.LayoutParams(0, dp(42), (cols - colUsed).toFloat())
                    )
                }
                row = LinearLayout(this).apply {
                    orientation = LinearLayout.HORIZONTAL
                    layoutParams = LinearLayout.LayoutParams(
                        LinearLayout.LayoutParams.MATCH_PARENT,
                        LinearLayout.LayoutParams.WRAP_CONTENT
                    ).apply { setMargins(0, 0, 0, dp(4)) }
                }
                candGridContainer.addView(row)
                colUsed = 0
            }
            val tv = TextView(this).apply {
                this.text = text
                textSize = maxOf(15f, config.candidateTextSizeSp - 1f)
                maxLines = 1
                gravity = Gravity.CENTER
                setPadding(dp(6), dp(9), dp(6), dp(9))
                setTextColor(if (i == 0) config.textPrimary else config.textSecondary)
                background = KeyboardDrawables.makePillDrawable(
                    d, config,
                    if (i == 0) config.candPrimaryBgColor else config.candBgColor,
                    if (i == 0) primaryStroke else null
                )
                setOnClickListener {
                    performKeyHaptic(it)
                    commitCandidate(i)
                }
            }
            val lp = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, span.toFloat())
            lp.setMargins(dp(3), 0, dp(3), 0)
            row.addView(tv, lp)
            colUsed += span
        }
        if (row != null && colUsed < cols) {
            val filler = View(this)
            row.addView(
                filler,
                LinearLayout.LayoutParams(0, dp(42), (cols - colUsed).toFloat())
            )
        }
    }

    private fun renderPinyinStrip(resetScroll: Boolean = false) {
        if (!viewReady) return
        val d = resources.displayMetrics.density
        pinyinBar.removeAllViews()
        leftPinyinBar.removeAllViews()
        if (resetScroll) {
            pinyinScroll.scrollTo(0, 0)
            leftPinyinScroll.scrollTo(0, 0)
        }
        val showT9Area = t9Mode && !symbolKeypadVisible && !candGridExpanded && !emojiPanelVisible
        val useLeft = config.t9StripPosition == KeyboardConfig.STRIP_LEFT
        val hasPinyins = t9Pinyins.isNotEmpty()
        pinyinScroll.visibility = if (showT9Area && !useLeft && hasPinyins) View.VISIBLE else View.GONE
        leftPinyinScroll.visibility = if (showT9Area && useLeft) View.VISIBLE else View.GONE
        if (!showT9Area) return

        // When left vertical strip is idle (no uncommitted T9 digits), show high-frequency
        // punctuation quick keys so the column stays useful with zero layout jump!
        if (useLeft && !hasPinyins) {
            for (sym in idleLeftPuncts) {
                val tv = TextView(this).apply {
                    text = sym
                    textSize = if (sym.length > 1) 14f else 18f
                    gravity = Gravity.CENTER
                    setPadding(dp(4), dp(8), dp(4), dp(8))
                    setTextColor(config.textPrimary)
                    background = KeyboardDrawables.makePillDrawable(
                        d, config, config.candBgColor,
                        if (config.keyStyle == KeyboardConfig.STYLE_OUTLINED) config.borderColor else null,
                        radiusDp = minOf(config.cornerRadiusDp.toFloat(), 8f)
                    )
                    setOnClickListener {
                        performKeyHaptic(it)
                        insertRaw(sym)
                    }
                }
                leftPinyinBar.addView(
                    tv,
                    LinearLayout.LayoutParams(
                        LinearLayout.LayoutParams.MATCH_PARENT,
                        LinearLayout.LayoutParams.WRAP_CONTENT
                    ).apply { setMargins(0, 0, 0, dp(4)) }
                )
            }
            return
        }

        if (!hasPinyins) return
        val count = minOf(t9Pinyins.size, T9_STRIP_LIMIT)
        for (i in 0 until count) {
            val selected = i == t9Selected
            val tv = TextView(this)
            tv.text = t9Pinyins[i]
            tv.textSize = if (useLeft) 13f else 15f
            tv.maxLines = 1
            tv.gravity = Gravity.CENTER
            tv.setPadding(if (useLeft) dp(4) else dp(12), dp(6), if (useLeft) dp(4) else dp(12), dp(6))
            tv.setTextColor(if (selected) Color.WHITE else config.textSecondary)
            tv.background = KeyboardDrawables.makePillDrawable(
                d, config,
                if (selected) config.accentColor else config.candBgColor,
                if (config.keyStyle == KeyboardConfig.STYLE_OUTLINED) config.borderColor else null,
                radiusDp = minOf(config.cornerRadiusDp.toFloat(), 8f)
            )
            tv.setOnClickListener {
                performKeyHaptic(it)
                onT9PinyinSelected(i)
            }
            if (useLeft) {
                val lp = LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT,
                    LinearLayout.LayoutParams.WRAP_CONTENT
                )
                lp.setMargins(0, 0, 0, dp(4))
                leftPinyinBar.addView(tv, lp)
            } else {
                val lp = LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.WRAP_CONTENT,
                    LinearLayout.LayoutParams.WRAP_CONTENT
                )
                lp.gravity = Gravity.CENTER_VERTICAL
                lp.setMargins(0, 0, dp(6), 0)
                pinyinBar.addView(tv, lp)
            }
        }
    }

    private fun onT9PinyinSelected(index: Int) {
        if (!t9Mode) return
        val chosen = t9Pinyins.getOrNull(index) ?: return
        t9LockedPinyin += chosen
        t9LockedLen = (t9LockedLen + chosen.length).coerceAtMost(t9Digits.length)
        t9Selected = 0
        t9Pinyins = emptyList()
        t9FilterSelected = t9LockedLen > 0
        updateComposingText()
        renderPinyinStrip()
        requestQuery()
    }

    private fun dp(v: Int): Int = (v * resources.displayMetrics.density + 0.5f).toInt()
}
