package com.objectforest.ime

import android.annotation.SuppressLint
import android.graphics.drawable.ColorDrawable
import android.os.Handler
import android.os.Looper
import android.text.InputType
import android.view.Gravity
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.inputmethodservice.InputMethodService
import android.view.inputmethod.EditorInfo
import android.widget.LinearLayout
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

        val PUNCT_CN = mapOf(
            ',' to "，", '.' to "。", '?' to "？", '!' to "！", ';' to "；", ':' to "：",
            '(' to "（", ')' to "）", '<' to "《", '>' to "》"
        )
    }

    private lateinit var rootView: View
    private lateinit var candidateBar: LinearLayout
    private lateinit var pinyinBar: LinearLayout
    private lateinit var pinyinScroll: View
    private lateinit var keyboard26: View
    private lateinit var keyboard9: View
    private lateinit var keypadSymbol: View
    private lateinit var btnLayout: TextView

    private val modeKeys = ArrayList<TextView>()
    private var viewReady = false

    private val mainHandler = Handler(Looper.getMainLooper())
    private val executor = Executors.newSingleThreadExecutor { r ->
        Thread(r, "of-ime-query").apply { isDaemon = true }
    }

    private lateinit var vuMode: VUMode

    // Input mode state (main thread only).
    private var cnMode = true
    private var t9Mode = false
    private var symbolKeypadVisible = false
    private var preedit = ""          // 26-key pinyin / VU preedit
    private var t9Digits = ""
    private var t9Pinyins: List<String> = emptyList()
    private var t9Selected = 0
    private var candidates: List<String> = emptyList()
    private var composingText = ""
    private var queryPending = false
    private var queryGen = 0
    private var allowSurrounding = true
    private var quoteOpenSingle = false
    private var quoteOpenDouble = false
    private var backspaceRepeat: Runnable? = null

    private val engineListener: (EngineStatus) -> Unit = { status -> onEngineStatus(status) }

    override fun onCreate() {
        super.onCreate()
        vuMode = VUMode(ModelAssetManager.emojiFile(this).absolutePath)
        ModelAssetManager.addListener(this, engineListener)
    }

    override fun onDestroy() {
        cancelBackspaceRepeat()
        ModelAssetManager.removeListener(engineListener)
        // Native engine is process-scoped (ModelAssetManager.isReady stays true), so do
        // not release it here: the service can be recreated in the same process.
        executor.shutdownNow()
        super.onDestroy()
    }

    override fun onEvaluateFullscreenMode(): Boolean = false

    override fun onCreateInputView(): View {
        rootView = layoutInflater.inflate(R.layout.keyboard_view, null)
        candidateBar = rootView.findViewById(R.id.candidateBar)
        pinyinBar = rootView.findViewById(R.id.pinyinBar)
        pinyinScroll = rootView.findViewById(R.id.pinyinScroll)
        keyboard26 = rootView.findViewById(R.id.keyboard26)
        keyboard9 = rootView.findViewById(R.id.keyboard9)
        keypadSymbol = rootView.findViewById(R.id.keypadSymbol)
        btnLayout = rootView.findViewById(R.id.btnLayout)
        btnLayout.setOnClickListener { onToggleLayout() }

        window?.window?.setBackgroundDrawable(ColorDrawable(getColor(R.color.kb_bg)))

        modeKeys.clear()
        wireKeys(rootView)
        viewReady = true
        updateModeUi()
        updateLayoutUi()
        updateKeyboardVisibility()
        renderCandidates()
        renderPinyinStrip()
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
            return t9Pinyins.getOrNull(t9Selected) ?: t9Digits
        }
        return preedit
    }

    private fun updateComposingText() {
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

    private fun requestQuery() {
        val gen = ++queryGen
        val t9 = t9Mode
        val rawPreedit = preedit
        val digits = t9Digits
        val selectedIdx = t9Selected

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
                val out: List<String> = try {
                    when {
                        t9 -> {
                            val pys = EngineBridge.queryT9Pinyins(digits)
                            pinyinsOut = pys
                            val py = pys.getOrNull(selectedIdx) ?: digits
                            if (ModelAssetManager.isReady) {
                                EngineBridge.query(context, py, TOP_K).map { it.text }
                            } else {
                                emptyList()
                            }
                        }
                        vu -> vuMode.query(rawPreedit)
                        else -> if (ModelAssetManager.isReady) {
                            EngineBridge.query(context, rawPreedit, TOP_K).map { it.text }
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
                    renderCandidates()
                    if (t9) renderPinyinStrip()
                }
            }
        } catch (_: RejectedExecutionException) {
            queryPending = false
        }
    }

    private fun onEngineStatus(status: EngineStatus) {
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
            insertRaw(ch.toString())
            return
        }
        if (t9Mode) return
        preedit += ch
        updateComposingText()
        requestQuery()
    }

    private fun onDigit(digit: Char) {
        if (!cnMode) {
            insertRaw(digit.toString())
            return
        }
        if (t9Mode) {
            if (digit !in '2'..'9') return
            t9Digits += digit
            t9Selected = 0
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

    private fun handleBackspace() {
        if (t9Mode) {
            if (t9Digits.isNotEmpty()) {
                t9Digits = t9Digits.dropLast(1)
                t9Selected = 0
                t9Pinyins = emptyList()
                updateComposingText()
                requestQuery()
            } else {
                deleteOneChar()
            }
            return
        }
        if (preedit.isNotEmpty()) {
            preedit = preedit.dropLast(1)
            if (preedit.isEmpty()) {
                candidates = emptyList()
                queryPending = false
                queryGen++
            }
            updateComposingText()
            if (preedit.isNotEmpty()) {
                requestQuery()
            } else {
                renderCandidates()
                renderPinyinStrip()
            }
            return
        }
        deleteOneChar()
    }

    private fun deleteOneChar() {
        try {
            currentInputConnection?.deleteSurroundingTextInCodePoints(1, 0)
        } catch (_: Throwable) {
        }
    }

    private fun onToggleMode() {
        if (cnMode) {
            if (isComposing()) commitRawComposition()
            cnMode = false
        } else {
            cnMode = true
        }
        updateModeUi()
    }

    private fun onToggleLayout() {
        clearComposition(resetNative = true)
        t9Mode = !t9Mode
        symbolKeypadVisible = false
        updateLayoutUi()
        updateKeyboardVisibility()
        renderCandidates()
    }

    private fun onToggleSymbols() {
        symbolKeypadVisible = !symbolKeypadVisible
        updateKeyboardVisibility()
    }

    private fun startVu(kind: Char) {
        clearComposition(resetNative = true)
        cnMode = true
        t9Mode = false
        symbolKeypadVisible = kind == 'v'
        preedit = kind.toString()
        updateModeUi()
        updateLayoutUi()
        updateKeyboardVisibility()
        updateComposingText()
        requestQuery()
    }

    private fun commitCandidate(index: Int) {
        if (index !in candidates.indices) return
        val text = candidates[index]
        if (t9Mode) {
            val py = t9Pinyins.getOrNull(t9Selected) ?: t9Digits
            doCommit(text, py, learn = true)
            return
        }
        val learn = !isVuActive() && preedit.isNotEmpty()
        doCommit(text, preedit, learn)
    }

    private fun commitRawComposition() {
        val text = displayPreedit()
        if (text.isEmpty()) return
        doCommit(text, "", learn = false)
    }

    private fun commitCompositionTop() {
        if (isComposing()) {
            if (candidates.isNotEmpty()) commitCandidate(0) else commitRawComposition()
        } else if (composingText.isNotEmpty()) {
            preedit = ""
            t9Digits = ""
            t9Pinyins = emptyList()
            t9Selected = 0
            candidates = emptyList()
            queryPending = false
            queryGen++
            updateComposingText()
            renderCandidates()
            renderPinyinStrip()
        }
    }

    private fun doCommit(text: String, pinyin: String, learn: Boolean) {
        if (text.isEmpty()) return
        queryGen++
        queryPending = false
        try {
            currentInputConnection?.commitText(text, 1)
        } catch (_: Throwable) {
        }
        composingText = ""
        preedit = ""
        t9Digits = ""
        t9Pinyins = emptyList()
        t9Selected = 0
        candidates = emptyList()
        renderCandidates()
        renderPinyinStrip()
        if (learn && pinyin.isNotEmpty()) {
            runBackground { EngineBridge.commit(pinyin, text) }
        }
    }

    private fun insertRaw(text: String) {
        if (text.isEmpty()) return
        try {
            currentInputConnection?.commitText(text, 1)
        } catch (_: Throwable) {
        }
    }

    private fun clearComposition(resetNative: Boolean) {
        if (isComposing() || composingText.isNotEmpty()) {
            preedit = ""
            t9Digits = ""
            t9Pinyins = emptyList()
            t9Selected = 0
            candidates = emptyList()
            queryPending = false
            queryGen++
            updateComposingText()
            renderCandidates()
            renderPinyinStrip()
        }
        if (resetNative) runBackground { EngineBridge.reset() }
    }

    // ---- UI wiring ---------------------------------------------------------

    private fun wireKeys(view: View) {
        if (view is ViewGroup) {
            for (i in 0 until view.childCount) wireKeys(view.getChildAt(i))
        }
        val tag = view.tag as? String ?: return
        if (tag == "mode") modeKeys.add(view as TextView)
        view.setOnClickListener { onKeyTag(tag) }
        if (tag == "backspace") attachBackspaceRepeat(view)
    }

    private fun onKeyTag(tag: String) {
        when {
            tag.startsWith("letter:") && tag.length > 7 -> onLetter(tag[7])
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

    @SuppressLint("ClickableViewAccessibility")
    private fun attachBackspaceRepeat(view: View) {
        view.setOnTouchListener { v, event ->
            when (event.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    v.isPressed = true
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

    private fun updateModeUi() {
        for (v in modeKeys) {
            v.text = if (cnMode) "中" else "En"
            v.setBackgroundResource(
                if (cnMode) R.drawable.key_accent_background else R.drawable.key_special_background
            )
        }
    }

    private fun updateLayoutUi() {
        btnLayout.text = if (t9Mode) "26键" else "9键"
    }

    private fun updateKeyboardVisibility() {
        if (!viewReady) return
        keyboard26.visibility = if (!t9Mode && !symbolKeypadVisible) View.VISIBLE else View.GONE
        keyboard9.visibility = if (t9Mode && !symbolKeypadVisible) View.VISIBLE else View.GONE
        keypadSymbol.visibility = if (symbolKeypadVisible) View.VISIBLE else View.GONE
        renderPinyinStrip()
    }

    private fun renderCandidates() {
        if (!viewReady) return
        candidateBar.removeAllViews()
        if (candidates.isEmpty()) {
            if (isComposing() && !queryPending && !ModelAssetManager.isReady) {
                val tv = TextView(this)
                tv.text = "引擎加载中…"
                tv.textSize = 13f
                tv.setTextColor(getColor(R.color.text_muted))
                tv.setPadding(dp(12), dp(8), dp(12), dp(8))
                candidateBar.addView(tv)
            }
            return
        }
        for (i in candidates.indices) {
            val tv = TextView(this)
            tv.text = candidates[i]
            tv.textSize = 20f
            tv.maxLines = 1
            tv.gravity = Gravity.CENTER
            tv.setPadding(dp(14), dp(7), dp(14), dp(7))
            tv.setTextColor(getColor(if (i == 0) R.color.text_primary else R.color.text_secondary))
            tv.setBackgroundResource(
                if (i == 0) R.drawable.candidate_primary_background
                else R.drawable.candidate_background
            )
            tv.setOnClickListener { commitCandidate(i) }
            val lp = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT,
                LinearLayout.LayoutParams.WRAP_CONTENT
            )
            lp.gravity = Gravity.CENTER_VERTICAL
            lp.setMargins(0, 0, dp(6), 0)
            candidateBar.addView(tv, lp)
        }
    }

    private fun renderPinyinStrip() {
        if (!viewReady) return
        pinyinBar.removeAllViews()
        val visible = t9Mode && !symbolKeypadVisible && t9Pinyins.isNotEmpty()
        pinyinScroll.visibility = if (visible) View.VISIBLE else View.GONE
        if (!visible) return
        val count = minOf(t9Pinyins.size, T9_STRIP_LIMIT)
        for (i in 0 until count) {
            val tv = TextView(this)
            tv.text = t9Pinyins[i]
            tv.textSize = 15f
            tv.maxLines = 1
            tv.gravity = Gravity.CENTER
            tv.setPadding(dp(12), dp(5), dp(12), dp(5))
            val selected = i == t9Selected
            tv.setTextColor(
                getColor(if (selected) R.color.text_primary else R.color.text_secondary)
            )
            tv.setBackgroundResource(
                if (selected) R.drawable.strip_selected_background else R.drawable.strip_background
            )
            tv.setOnClickListener { onT9PinyinSelected(i) }
            val lp = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT,
                LinearLayout.LayoutParams.WRAP_CONTENT
            )
            lp.gravity = Gravity.CENTER_VERTICAL
            lp.setMargins(0, 0, dp(6), 0)
            pinyinBar.addView(tv, lp)
        }
    }

    private fun onT9PinyinSelected(index: Int) {
        if (!t9Mode || index !in t9Pinyins.indices) return
        t9Selected = index
        updateComposingText()
        renderPinyinStrip()
        requestQuery()
    }

    private fun dp(v: Int): Int = (v * resources.displayMetrics.density + 0.5f).toInt()
}
