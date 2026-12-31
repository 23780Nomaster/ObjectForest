package com.objectforest.ime

import android.content.Context
import android.content.res.ColorStateList
import android.graphics.Color
import android.graphics.drawable.Drawable
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.LayerDrawable
import android.graphics.drawable.RippleDrawable
import org.json.JSONArray
import org.json.JSONObject

data class SwipeActions(
    val up: String = "",
    val down: String = "",
    val left: String = "",
    val right: String = ""
) {
    fun isEmpty(): Boolean = up.isEmpty() && down.isEmpty() && left.isEmpty() && right.isEmpty()

    fun get(dir: String): String = when (dir) {
        "up" -> up
        "down" -> down
        "left" -> left
        "right" -> right
        else -> ""
    }

    fun withDir(dir: String, value: String): SwipeActions = when (dir) {
        "up" -> copy(up = value)
        "down" -> copy(down = value)
        "left" -> copy(left = value)
        "right" -> copy(right = value)
        else -> this
    }
}

/**
 * Single source of truth for ObjectForest Android keyboard appearance & modular layout.
 * Serialized to JSON in SharedPreferences and importable/exportable for community sharing.
 */
data class KeyboardConfig(
    val presetId: String = "gboard_dark",
    // Module 1: Theme / colors / material
    val bgColor: Int = Color.parseColor("#141923"),
    val keyColor: Int = Color.parseColor("#283142"),
    val keySpecialColor: Int = Color.parseColor("#1E2634"),
    val accentColor: Int = Color.parseColor("#3B6FD8"),
    val textPrimary: Int = Color.parseColor("#EEF2F8"),
    val textSecondary: Int = Color.parseColor("#98A6BC"),
    val candBgColor: Int = Color.parseColor("#222B3A"),
    val candPrimaryBgColor: Int = Color.parseColor("#24364F"),
    val borderColor: Int = Color.parseColor("#344156"),
    val keyStyle: String = STYLE_FLAT,          // "flat" | "outlined" | "elevated"
    val cornerRadiusDp: Int = 8,                // 0..18
    // Module 2: Toolbar slots
    val showLayoutBtn: Boolean = true,
    val showVuButtons: Boolean = false,
    // Module 3: Candidates & T9 pinyin strip
    val candidateTextSizeSp: Int = 19,          // 15..24
    val gridColumns: Int = 4,                   // 3..5
    val t9StripPosition: String = STRIP_LEFT,   // "left" | "below"
    // Module 4: Keyboard layout
    val showNumberRow: Boolean = false,         // dedicated 1..0 row on 26-key
    val keyboardHeightDp: Int = 216,            // 186..270
    val keyGapDp: Int = 2,                      // 1..6
    val keyTextSizeSp: Int = 20,                // 15..24
    // Module 5: Feedback, memory & typing UX
    val hapticStrength: Int = 1,                // 0=off, 1=light, 2=medium, 3=strong
    val soundEnabled: Boolean = false,
    val popupPreview: Boolean = true,
    val memoryHalfLifeDays: Int = 30,           // 3 | 7 | 30 | 90 | 365
    val memoryMinCount: Int = 1,                // 1 | 2 | 3 (anti-typo threshold)
    val fuzzyFlags: Int = 0,                    // FuzzyFlag bitmask (engine/src/lexicon.hpp)
    val quickPuncts: List<String> = DEFAULT_QUICK_PUNCTS,
    // Module 6: Per-key 4-way swipe gestures
    val showQuickDigitsOnSwipe: Boolean = true,
    val keyBindings: Map<String, SwipeActions> = emptyMap()
) {
    val isDark: Boolean
        get() {
            val lum = (0.299 * Color.red(bgColor) +
                0.587 * Color.green(bgColor) +
                0.114 * Color.blue(bgColor)) / 255.0
            return lum < 0.5
        }

    val rippleColor: Int
        get() = if (isDark) Color.parseColor("#38FFFFFF") else Color.parseColor("#22000000")

    fun toJsonString(pretty: Boolean = false): String {
        val o = JSONObject()
        o.put("presetId", presetId)
        o.put("bgColor", colorHex(bgColor))
        o.put("keyColor", colorHex(keyColor))
        o.put("keySpecialColor", colorHex(keySpecialColor))
        o.put("accentColor", colorHex(accentColor))
        o.put("textPrimary", colorHex(textPrimary))
        o.put("textSecondary", colorHex(textSecondary))
        o.put("candBgColor", colorHex(candBgColor))
        o.put("candPrimaryBgColor", colorHex(candPrimaryBgColor))
        o.put("borderColor", colorHex(borderColor))
        o.put("keyStyle", keyStyle)
        o.put("cornerRadiusDp", cornerRadiusDp)
        o.put("showLayoutBtn", showLayoutBtn)
        o.put("showVuButtons", showVuButtons)
        o.put("candidateTextSizeSp", candidateTextSizeSp)
        o.put("gridColumns", gridColumns)
        o.put("t9StripPosition", t9StripPosition)
        o.put("showNumberRow", showNumberRow)
        o.put("keyboardHeightDp", keyboardHeightDp)
        o.put("keyGapDp", keyGapDp)
        o.put("keyTextSizeSp", keyTextSizeSp)
        o.put("hapticStrength", hapticStrength)
        o.put("soundEnabled", soundEnabled)
        o.put("popupPreview", popupPreview)
        o.put("memoryHalfLifeDays", memoryHalfLifeDays)
        o.put("memoryMinCount", memoryMinCount)
        o.put("fuzzyFlags", fuzzyFlags)
        o.put("quickPuncts", JSONArray(quickPuncts))
        o.put("showQuickDigitsOnSwipe", showQuickDigitsOnSwipe)
        val kb = JSONObject()
        for ((tag, a) in keyBindings) {
            if (a.isEmpty()) continue
            val dirs = JSONObject()
            if (a.up.isNotEmpty()) dirs.put("up", a.up)
            if (a.down.isNotEmpty()) dirs.put("down", a.down)
            if (a.left.isNotEmpty()) dirs.put("left", a.left)
            if (a.right.isNotEmpty()) dirs.put("right", a.right)
            kb.put(tag, dirs)
        }
        o.put("keyBindings", kb)
        return if (pretty) o.toString(2) else o.toString()
    }

    companion object {
        const val STYLE_FLAT = "flat"
        const val STYLE_OUTLINED = "outlined"
        const val STYLE_ELEVATED = "elevated"

        const val STRIP_BELOW = "below"
        const val STRIP_LEFT = "left"

        val DEFAULT_QUICK_PUNCTS: List<String> = listOf("“”", "（）", "《》", "—", "@", "#")

        fun colorHex(color: Int): String = String.format("#%08X", color)

        private fun parseColorOr(o: JSONObject, key: String, fallback: Int): Int {
            val s = o.optString(key, "")
            if (s.isEmpty()) return fallback
            return runCatching { Color.parseColor(s) }.getOrDefault(fallback)
        }

        fun fromJsonString(raw: String, fallback: KeyboardConfig = KeyboardPresets.gboardDark): KeyboardConfig {
            val o = JSONObject(raw)
            val style = o.optString("keyStyle", fallback.keyStyle).let {
                if (it == STYLE_FLAT || it == STYLE_OUTLINED || it == STYLE_ELEVATED) it else STYLE_FLAT
            }
            val stripPos = o.optString("t9StripPosition", fallback.t9StripPosition).let {
                if (it == STRIP_LEFT || it == STRIP_BELOW) it else STRIP_BELOW
            }
            return KeyboardConfig(
                presetId = o.optString("presetId", "custom"),
                bgColor = parseColorOr(o, "bgColor", fallback.bgColor),
                keyColor = parseColorOr(o, "keyColor", fallback.keyColor),
                keySpecialColor = parseColorOr(o, "keySpecialColor", fallback.keySpecialColor),
                accentColor = parseColorOr(o, "accentColor", fallback.accentColor),
                textPrimary = parseColorOr(o, "textPrimary", fallback.textPrimary),
                textSecondary = parseColorOr(o, "textSecondary", fallback.textSecondary),
                candBgColor = parseColorOr(o, "candBgColor", fallback.candBgColor),
                candPrimaryBgColor = parseColorOr(o, "candPrimaryBgColor", fallback.candPrimaryBgColor),
                borderColor = parseColorOr(o, "borderColor", fallback.borderColor),
                keyStyle = style,
                cornerRadiusDp = o.optInt("cornerRadiusDp", fallback.cornerRadiusDp).coerceIn(0, 18),
                showLayoutBtn = o.optBoolean("showLayoutBtn", fallback.showLayoutBtn),
                showVuButtons = o.optBoolean("showVuButtons", fallback.showVuButtons),
                candidateTextSizeSp = o.optInt("candidateTextSizeSp", fallback.candidateTextSizeSp).coerceIn(15, 24),
                gridColumns = o.optInt("gridColumns", fallback.gridColumns).coerceIn(3, 5),
                t9StripPosition = stripPos,
                showNumberRow = o.optBoolean("showNumberRow", fallback.showNumberRow),
                keyboardHeightDp = o.optInt("keyboardHeightDp", fallback.keyboardHeightDp).coerceIn(186, 270),
                keyGapDp = o.optInt("keyGapDp", fallback.keyGapDp).coerceIn(1, 6),
                keyTextSizeSp = o.optInt("keyTextSizeSp", fallback.keyTextSizeSp).coerceIn(15, 24),
                hapticStrength = o.optInt("hapticStrength", fallback.hapticStrength).coerceIn(0, 3),
                soundEnabled = o.optBoolean("soundEnabled", fallback.soundEnabled),
                popupPreview = o.optBoolean("popupPreview", fallback.popupPreview),
                memoryHalfLifeDays = o.optInt("memoryHalfLifeDays", fallback.memoryHalfLifeDays).coerceIn(1, 3650),
                memoryMinCount = o.optInt("memoryMinCount", fallback.memoryMinCount).coerceIn(1, 10),
                fuzzyFlags = o.optInt("fuzzyFlags", fallback.fuzzyFlags) and 0x7FF,
                quickPuncts = o.optJSONArray("quickPuncts")?.let { arr ->
                    val list = ArrayList<String>(6)
                    for (i in 0 until arr.length()) {
                        val s = arr.optString(i, "")
                        if (s.isNotEmpty()) list.add(s)
                    }
                    if (list.size == 6) list else fallback.quickPuncts
                } ?: fallback.quickPuncts,
                showQuickDigitsOnSwipe = o.optBoolean(
                    "showQuickDigitsOnSwipe", fallback.showQuickDigitsOnSwipe
                ),
                keyBindings = o.optJSONObject("keyBindings")?.let { obj ->
                    val map = LinkedHashMap<String, SwipeActions>()
                    val keys = obj.keys()
                    while (keys.hasNext()) {
                        val tag = keys.next()
                        val dirs = obj.optJSONObject(tag) ?: continue
                        val acts = SwipeActions(
                            up = dirs.optString("up", ""),
                            down = dirs.optString("down", ""),
                            left = dirs.optString("left", ""),
                            right = dirs.optString("right", "")
                        )
                        if (!acts.isEmpty()) map[tag] = acts
                    }
                    map
                } ?: fallback.keyBindings
            )
        }
    }
}

data class KeyboardPreset(
    val id: String,
    val name: String,
    val subtitle: String,
    val config: KeyboardConfig
)

object KeyboardPresets {
    val gboardDark = KeyboardConfig(
        presetId = "gboard_dark",
        bgColor = Color.parseColor("#141923"),
        keyColor = Color.parseColor("#283142"),
        keySpecialColor = Color.parseColor("#1E2634"),
        accentColor = Color.parseColor("#3B6FD8"),
        textPrimary = Color.parseColor("#EEF2F8"),
        textSecondary = Color.parseColor("#98A6BC"),
        candBgColor = Color.parseColor("#222B3A"),
        candPrimaryBgColor = Color.parseColor("#24364F"),
        borderColor = Color.parseColor("#344156"),
        keyStyle = KeyboardConfig.STYLE_FLAT,
        cornerRadiusDp = 9,
        keyboardHeightDp = 216,
        t9StripPosition = KeyboardConfig.STRIP_LEFT
    )

    val gboardLight = KeyboardConfig(
        presetId = "gboard_light",
        bgColor = Color.parseColor("#ECEFF4"),
        keyColor = Color.parseColor("#FFFFFF"),
        keySpecialColor = Color.parseColor("#DCE2EB"),
        accentColor = Color.parseColor("#1A73E8"),
        textPrimary = Color.parseColor("#1F2329"),
        textSecondary = Color.parseColor("#5A6577"),
        candBgColor = Color.parseColor("#E3E8F0"),
        candPrimaryBgColor = Color.parseColor("#D2E3FC"),
        borderColor = Color.parseColor("#C7D0DC"),
        keyStyle = KeyboardConfig.STYLE_ELEVATED,
        cornerRadiusDp = 8,
        keyboardHeightDp = 216,
        t9StripPosition = KeyboardConfig.STRIP_BELOW
    )

    val iosLight = KeyboardConfig(
        presetId = "ios_light",
        bgColor = Color.parseColor("#D1D5DB"),
        keyColor = Color.parseColor("#FFFFFF"),
        keySpecialColor = Color.parseColor("#ACB3BE"),
        accentColor = Color.parseColor("#007AFF"),
        textPrimary = Color.parseColor("#111827"),
        textSecondary = Color.parseColor("#374151"),
        candBgColor = Color.parseColor("#E5E7EB"),
        candPrimaryBgColor = Color.parseColor("#DCEBFF"),
        borderColor = Color.parseColor("#9CA3AF"),
        keyStyle = KeyboardConfig.STYLE_ELEVATED,
        cornerRadiusDp = 6,
        keyboardHeightDp = 224,
        keyGapDp = 3,
        t9StripPosition = KeyboardConfig.STRIP_BELOW
    )

    val sogouClassic = KeyboardConfig(
        presetId = "sogou_classic",
        bgColor = Color.parseColor("#1C1F26"),
        keyColor = Color.parseColor("#2E333E"),
        keySpecialColor = Color.parseColor("#252A34"),
        accentColor = Color.parseColor("#FF7A2F"),
        textPrimary = Color.parseColor("#F5F7FA"),
        textSecondary = Color.parseColor("#A3AEBF"),
        candBgColor = Color.parseColor("#262B35"),
        candPrimaryBgColor = Color.parseColor("#472C1E"),
        borderColor = Color.parseColor("#3D4452"),
        keyStyle = KeyboardConfig.STYLE_OUTLINED,
        cornerRadiusDp = 6,
        keyboardHeightDp = 208,
        keyGapDp = 2,
        t9StripPosition = KeyboardConfig.STRIP_LEFT,
        showVuButtons = true
    )

    val forest = KeyboardConfig(
        presetId = "forest",
        bgColor = Color.parseColor("#0D1815"),
        keyColor = Color.parseColor("#1A2D28"),
        keySpecialColor = Color.parseColor("#13231F"),
        accentColor = Color.parseColor("#2BA87B"),
        textPrimary = Color.parseColor("#EAF5F0"),
        textSecondary = Color.parseColor("#8FB0A4"),
        candBgColor = Color.parseColor("#162823"),
        candPrimaryBgColor = Color.parseColor("#1C3D32"),
        borderColor = Color.parseColor("#28463D"),
        keyStyle = KeyboardConfig.STYLE_OUTLINED,
        cornerRadiusDp = 11,
        keyboardHeightDp = 216,
        t9StripPosition = KeyboardConfig.STRIP_BELOW
    )

    val oledTerm = KeyboardConfig(
        presetId = "oled_term",
        bgColor = Color.parseColor("#000000"),
        keyColor = Color.parseColor("#0B0F14"),
        keySpecialColor = Color.parseColor("#05080B"),
        accentColor = Color.parseColor("#00BFA5"),
        textPrimary = Color.parseColor("#E6F4F1"),
        textSecondary = Color.parseColor("#6E8B87"),
        candBgColor = Color.parseColor("#0E141B"),
        candPrimaryBgColor = Color.parseColor("#0A2E29"),
        borderColor = Color.parseColor("#1E3333"),
        keyStyle = KeyboardConfig.STYLE_OUTLINED,
        cornerRadiusDp = 4,
        keyboardHeightDp = 212,
        keyGapDp = 2,
        showNumberRow = true,
        t9StripPosition = KeyboardConfig.STRIP_LEFT
    )

    val all: List<KeyboardPreset> = listOf(
        KeyboardPreset("forest", "野草青", "品牌专属 · 描边", forest),
        KeyboardPreset("gboard_dark", "Gboard 暗夜", "扁平 · 胶囊", gboardDark),
        KeyboardPreset("gboard_light", "Gboard 浅色", "纯净 · 立体", gboardLight),
        KeyboardPreset("ios_light", "苹果/微信", "留白 · 立体", iosLight),
        KeyboardPreset("sogou_classic", "搜狗经典", "紧凑 · 左侧拼音", sogouClassic),
        KeyboardPreset("oled_term", "OLED 极客", "纯黑 · 数字行", oledTerm)
    )

    fun byId(id: String): KeyboardPreset? = all.firstOrNull { it.id == id }
}

object GesturePresets {
    fun defaultBindings(): Map<String, SwipeActions> = emptyMap()

    fun geekBindings(): Map<String, SwipeActions> {
        val map = LinkedHashMap<String, SwipeActions>()
        val top = "qwertyuiop"
        val digits = "1234567890"
        val shifts = "!@#\$%^&*()"
        for (i in top.indices) {
            map["letter:${top[i]}"] = SwipeActions(
                up = "text:${digits[i]}",
                down = "text:${shifts[i]}"
            )
        }
        map["letter:a"] = SwipeActions(left = "text:，", right = "text:。")
        map["letter:s"] = SwipeActions(left = "text:？", right = "text:！")
        map["letter:d"] = SwipeActions(left = "text:、", right = "text:：")
        map["letter:f"] = SwipeActions(left = "text:“”", right = "text:（）")
        map["letter:z"] = SwipeActions(left = "text:（", right = "text:）")
        map["letter:x"] = SwipeActions(left = "text:《", right = "text:》")
        map["letter:c"] = SwipeActions(left = "text:“", right = "text:”")
        map["letter:v"] = SwipeActions(left = "text:…", right = "text:—")
        return map
    }
}

object KeyboardConfigStore {
    private const val PREFS = "objectforest_kb_config"
    private const val KEY_JSON = "config_json"

    @Volatile
    var version: Int = 0
        private set

    fun load(context: Context): KeyboardConfig {
        val sp = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
        val raw = sp.getString(KEY_JSON, null) ?: return KeyboardPresets.gboardDark
        return runCatching { KeyboardConfig.fromJsonString(raw) }
            .getOrDefault(KeyboardPresets.gboardDark)
    }

    fun save(context: Context, config: KeyboardConfig) {
        val sp = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
        sp.edit().putString(KEY_JSON, config.toJsonString()).apply()
        version++
    }
}

object KeyboardDrawables {
    private fun dpF(density: Float, dp: Float): Float = dp * density
    private fun dpI(density: Float, dp: Float): Int = (dp * density + 0.5f).toInt()

    private fun darken(color: Int, factor: Float): Int {
        val r = (Color.red(color) * factor).toInt().coerceIn(0, 255)
        val g = (Color.green(color) * factor).toInt().coerceIn(0, 255)
        val b = (Color.blue(color) * factor).toInt().coerceIn(0, 255)
        return Color.argb(Color.alpha(color), r, g, b)
    }

    fun makeKeyDrawable(
        density: Float,
        cfg: KeyboardConfig,
        fillColor: Int,
        ripple: Boolean = true
    ): Drawable {
        val radius = dpF(density, cfg.cornerRadiusDp.toFloat())
        val base: Drawable = when (cfg.keyStyle) {
            KeyboardConfig.STYLE_OUTLINED -> GradientDrawable().apply {
                shape = GradientDrawable.RECTANGLE
                cornerRadius = radius
                setColor(fillColor)
                setStroke(maxOf(1, dpI(density, 1f)), cfg.borderColor)
            }
            KeyboardConfig.STYLE_ELEVATED -> {
                val shadow = GradientDrawable().apply {
                    shape = GradientDrawable.RECTANGLE
                    cornerRadius = radius
                    setColor(if (cfg.isDark) darken(fillColor, 0.55f) else darken(fillColor, 0.80f))
                }
                val top = GradientDrawable().apply {
                    shape = GradientDrawable.RECTANGLE
                    cornerRadius = radius
                    setColor(fillColor)
                }
                LayerDrawable(arrayOf(shadow, top)).apply {
                    setLayerInset(1, 0, 0, 0, maxOf(2, dpI(density, 1.5f)))
                }
            }
            else -> GradientDrawable().apply {
                shape = GradientDrawable.RECTANGLE
                cornerRadius = radius
                setColor(fillColor)
            }
        }
        if (!ripple) return base
        val mask = GradientDrawable().apply {
            shape = GradientDrawable.RECTANGLE
            cornerRadius = radius
            setColor(Color.WHITE)
        }
        return RippleDrawable(ColorStateList.valueOf(cfg.rippleColor), base, mask)
    }

    fun makePillDrawable(
        density: Float,
        cfg: KeyboardConfig,
        fillColor: Int,
        strokeColor: Int? = null,
        radiusDp: Float = minOf(cfg.cornerRadiusDp.toFloat(), 10f)
    ): Drawable {
        val r = dpF(density, radiusDp)
        val gd = GradientDrawable().apply {
            shape = GradientDrawable.RECTANGLE
            cornerRadius = r
            setColor(fillColor)
            if (strokeColor != null) {
                setStroke(maxOf(1, dpI(density, 1f)), strokeColor)
            }
        }
        val mask = GradientDrawable().apply {
            shape = GradientDrawable.RECTANGLE
            cornerRadius = r
            setColor(Color.WHITE)
        }
        return RippleDrawable(ColorStateList.valueOf(cfg.rippleColor), gd, mask)
    }

    fun makePopupDrawable(density: Float, cfg: KeyboardConfig): Drawable {
        return GradientDrawable().apply {
            shape = GradientDrawable.RECTANGLE
            cornerRadius = dpF(density, maxOf(6f, cfg.cornerRadiusDp.toFloat()))
            setColor(cfg.keyColor)
            setStroke(maxOf(1, dpI(density, 1.2f)), cfg.accentColor)
        }
    }
}
