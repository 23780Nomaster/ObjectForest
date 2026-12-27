package com.objectforest.ime

import java.io.File
import java.time.LocalDateTime
import java.time.format.DateTimeFormatter
import java.util.Locale

private data class SymbolGroup(
    val pinyins: List<String>,
    val initials: List<String>,
    val keywords: List<String>,
    val symbols: List<String>
)

private data class EmojiRow(
    val pinyin: String,
    val initials: String,
    val keyword: String,
    val emoji: String
)

private val V_STARTER = listOf(
    "，", "。", "？", "！", "、", "；", "：", "…", "—", "～",
    "·", "“", "”", "‘", "’", "（", "）", "【", "】", "《",
    "》", "〈", "〉", "「", "」", "『", "』", "〔", "〕", "〖",
    "〗", "→", "←", "↑", "↓", "↔", "↕", "↖", "↗", "↘",
    "↙", "↩", "↪", "⇒", "⇐", "⇔", "±", "×", "÷", "≠",
    "≈", "≤", "≥", "∞", "√", "∑", "∏", "∫", "∮", "∂",
    "∆", "∈", "⊂", "∪", "∩", "①", "②", "③", "④", "⑤",
    "⑥", "⑦", "⑧", "⑨", "⑩", "⑪", "⑫", "⑬", "⑭", "⑮",
    "⑯", "⑰", "⑱", "⑲", "⑳", "Ⅰ", "Ⅱ", "Ⅲ", "Ⅳ", "Ⅴ",
    "Ⅵ", "Ⅶ", "Ⅷ", "Ⅸ", "Ⅹ", "Ⅺ", "Ⅻ", "¥", "\$", "€",
    "£", "¢", "℃", "℉", "°", "‰", "㎡", "㎞", "㎏", "㎝",
    "㎜", "α", "β", "γ", "δ", "ε", "ζ", "η", "θ", "ι",
    "κ", "λ", "μ", "ν", "ξ", "ο", "ρ", "σ", "τ", "υ",
    "φ", "χ", "ψ", "ω", "Α", "Β", "Γ", "Δ", "Ε", "Ζ",
    "Η", "Θ", "Ι", "Κ", "Λ", "Μ", "Ν", "Ξ", "Ο", "Π",
    "Ρ", "Σ", "Τ", "Υ", "Φ", "Χ", "Ψ", "Ω", "★", "☆",
    "◆", "◇", "■", "□", "●", "○", "◎", "▲", "△", "▼",
    "▽", "◀", "▶", "⌘", "⌥", "⌃", "⇧", "©", "®", "™",
    "§", "¶", "†", "‡", "✓", "✔", "✗", "✘", "☑", "☒",
    "⚠", "♻", "⚡", "♥", "日期", "时间"
)

private val TOP_EMOJIS = listOf(
    "😂", "😄", "😊", "🤣", "👍", "❤️", "🔥", "🎉", "😭",
    "🙏", "🤔", "✨", "😍", "👌", "😅"
)

private const val WEEKDAYS = "一二三四五六日"
private const val CN_DIGITS = "零一二三四五六七八九"
private const val CN_UPPER_DIGITS = "零壹贰叁肆伍陆柒捌玖"
private val CN_UNITS = arrayOf("", "十", "百", "千")
private val CN_UPPER_UNITS = arrayOf("", "拾", "佰", "仟")

private val SYMBOL_GROUPS = listOf(
    SymbolGroup(
        listOf("duihao", "duigou"), listOf("dh"),
        listOf("对号", "对勾", "勾号", "正确"), codePoints("✓✔√☑✅")
    ),
    SymbolGroup(
        listOf("cuohao"), listOf("ch"),
        listOf("错号", "叉号", "错误"), codePoints("×✗✘☒❌❎✖")
    ),
    SymbolGroup(
        listOf("jiantou"), listOf("jt"),
        listOf("箭头", "方向", "指向"), codePoints("→←↑↓↔↕↖↗↘↙↩↪↺↻↵⇐⇑⇒⇓⇔⇕⇖⇗⇘⇙⇦⇧⇨⇩⟵⟶⟷⟸⟹⟺➔➜➝➞➟➠➡⬅⬆⬇➤➥➦➧➨➩➪➫➬➭➮➯➱⤴⤵⤶⤷")
    ),
    SymbolGroup(
        listOf("xing", "xingxing"), listOf("xx"),
        listOf("星星", "星", "五角星"), codePoints("★☆✦✧✩✪✫✬✭✮✯✰⭐🌟✴✳❇")
    ),
    SymbolGroup(
        listOf("xin", "aixin", "hongxin"), listOf("ax"),
        listOf("爱心", "心", "红心"), codePoints("♥❤♡💕💖💗💙💚💛💜🧡🤍🖤🤎💔💓💞💟❣")
    ),
    SymbolGroup(
        listOf("shu", "shuxue", "shuxuefuhao"), listOf("sx"),
        listOf("数学", "运算", "数学符号"),
        codePoints(
            "±×÷≠≈≤≥∞√∑∏∫∮∂∆∇∈∉∋⊂⊃⊄⊆⊇∪∩∧∨¬∀∃∄∅∝∴∵∠⊥∥≌≅≡∽∼≃≪≫≮≯⊕" +
            "⊗⊙½⅓⅔¼¾⅕⅖⅗⅘⅙⅚⅛⅜⅝⅞′″‴⁰¹²³⁴⁵⁶⁷⁸⁹⁺⁻⁼⁽⁾ⁿ₀₁₂₃₄₅₆₇₈₉₊₋₌₍" +
            "₎"
        )
    ),
    SymbolGroup(
        listOf("wen", "wendu", "baifendu"), listOf("wd"),
        listOf("温度", "度", "百分号"), codePoints("°℃℉‰%§※")
    ),
    SymbolGroup(
        listOf("kuohao", "yinhao", "guahao"), listOf("kh", "yh"),
        listOf("括号", "引号", "括号引号"), codePoints("（）[]【】《》〈〉「」『』〔〕〖〗〘〙〚〛(){}<>“”‘’＂＇‹›«»„‟‚‛〝〞〟")
    ),
    SymbolGroup(
        listOf("xuhao", "quanhao", "bianhao"), listOf("xh"),
        listOf("序号", "编号", "圈号", "序号圈号"),
        codePoints(
            "①②③④⑤⑥⑦⑧⑨⑩⑪⑫⑬⑭⑮⑯⑰⑱⑲⑳⓪㉑㉒㉓㉔㉕㉖㉗㉘㉙㉚㉛㉜㉝㉞㉟ⅠⅡⅢⅣⅤⅥⅦⅧⅨⅩⅪⅫⅰⅱ" +
            "ⅲⅳⅴⅵⅶⅷⅸⅹⅺⅻ⒈⒉⒊⒋⒌⒍⒎⒏⒐⒑⒒⒓⒔⒕⒖⒗⒘⒙⒚⒛⑴⑵⑶⑷⑸⑹⑺⑻⑼⑽⑾⑿⒀⒁⒂⒃⒄⒅⒆⒇" +
            "❶❷❸❹❺❻❼❽❾❿⓫⓬⓭⓮⓯⓰⓱⓲⓳⓴㈠㈡㈢㈣㈤㈥㈦㈧㈨㈩"
        )
    ),
    SymbolGroup(
        listOf("huobi", "danwei", "huobidanwei", "qian"), listOf("hb", "dw"),
        listOf("货币", "单位", "货币单位", "钱", "货币符号"),
        codePoints("¥￥\$€£¢₩₽₹₺₪₫₴₦₱₡₲₵₸₭₮฿৳¤℃℉°‰％%㎡㎢㎥㎞㎝㎜㎛㎏㎎㎖㎘㎕㎤㎟㎠㎧㎩㎫㎳㎷㎸㎼㎾㎿㏀㏁㏄ℓ")
    ),
    SymbolGroup(
        listOf("xila", "xilazimu"), listOf("xl"),
        listOf("希腊", "希腊字母", "字母"), codePoints("αβγδεζηθικλμνξοπρστυφχψωςϑϒϓϔϕϖΑΒΓΔΕΖΗΘΙΚΛΜΝΞΟΠΡΣΤΥΦΧΨΩ")
    ),
    SymbolGroup(
        listOf("tuxing", "jihe", "xingzhuang", "jihexingzhuang"), listOf("tx", "jh", "xz"),
        listOf("几何", "图形", "形状", "几何图形"),
        codePoints("★☆✦✧✩✪✫✬✭✮✯✰◆◇◈◉●○◎◐◑◒◓◔◕◖◗◘◙■□▪▫▬▭▮▯▰▱▲△▼▽◀◁▶▷◄►◢◣◤◥◊⬛⬜⬤⬥⭕")
    ),
    SymbolGroup(
        listOf("teshu", "fuhao", "teshufuhao"), listOf("ts", "fh"),
        listOf("特殊", "特殊符号", "符号", "标记"),
        codePoints("⌘⌥⌃⇧⌫⌦⏎␣⎋©®™℠§¶†‡•‣◦⁂※⁎✓✔✕✖✗✘☐☑☒⚠☀☁☂☃☄♠♣♥♦♨♻☮☯♀♂⚡☕⚙⚖⚓⚔✉✏✒✂☎☏⌂⌛⌚⏰⏳⏩⏪⏫⏬⏸⏹⏺")
    ),
    SymbolGroup(
        listOf("yinyue", "yinpu", "yinfu"), listOf("yy"),
        listOf("音乐", "音符", "乐谱"), codePoints("♩♪♫♬♭♯♮🎵🎶🎼🎹🎸🥁🎺🎻")
    ),
    SymbolGroup(
        listOf("sanjiao", "sanjiaoxing"), listOf("sj"),
        listOf("三角", "三角形"), codePoints("△▲▽▼⊿◢◣◤◥")
    ),
    SymbolGroup(
        listOf("fangkuai", "fangkuang"), listOf("fk"),
        listOf("方块", "方框", "方形"), codePoints("□■◆◇○●◎◈◉◊▪▫▬▭▮▯▰▱⬛⬜⬤⬥")
    ),
    SymbolGroup(
        listOf("dian", "yuandian"), listOf("d"),
        listOf("点", "圆点", "省略号"), codePoints("·•…‥※◦‣⁂⁎∙⋅⏺")
    ),
    SymbolGroup(
        listOf("biaodian", "zhongwenbiaodian"), listOf("bd"),
        listOf("标点", "中文标点", "标点符号"), codePoints("，。？！、；：…—–～·“”‘’（）【】《》〈〉「」『』〔〕〖〗〘〙〚〛〃々〇｡｢｣､．﹏﹉﹊")
    )
)

private val FALLBACK_EMOJI = listOf(
    EmojiRow("xiao", "x", "笑 微笑", "😂"),
    EmojiRow("xiao", "x", "笑 大笑", "😄"),
    EmojiRow("kaixin", "kx", "开心", "😊"),
    EmojiRow("haha", "hh", "哈哈", "🤣"),
    EmojiRow("zan", "z", "赞 点赞", "👍"),
    EmojiRow("ai", "a", "爱 爱心", "❤️"),
    EmojiRow("huo", "h", "火 热门", "🔥"),
    EmojiRow("qingzhu", "qz", "庆祝", "🎉"),
    EmojiRow("ku", "k", "哭", "😭"),
    EmojiRow("qidao", "qd", "祈祷 拜托", "🙏"),
    EmojiRow("sikao", "sk", "思考", "🤔"),
    EmojiRow("shanliang", "sl", "闪亮 闪光", "✨"),
    EmojiRow("xihuan", "xh", "喜欢", "😍"),
    EmojiRow("hao", "h", "好的", "👌"),
    EmojiRow("ganga", "gg", "尴尬", "😅"),
    EmojiRow("gaoxing", "gx", "高兴", "😄")
)

private val DATE_CN: DateTimeFormatter = DateTimeFormatter.ofPattern("yyyy年MM月dd日", Locale.ROOT)
private val DATE_DASH: DateTimeFormatter = DateTimeFormatter.ofPattern("yyyy-MM-dd", Locale.ROOT)
private val DATE_SLASH: DateTimeFormatter = DateTimeFormatter.ofPattern("yyyy/MM/dd", Locale.ROOT)
private val TIME_HM: DateTimeFormatter = DateTimeFormatter.ofPattern("HH:mm", Locale.ROOT)
private val TIME_HMS: DateTimeFormatter = DateTimeFormatter.ofPattern("HH:mm:ss", Locale.ROOT)

private fun codePoints(s: String): List<String> {
    val out = ArrayList<String>()
    var i = 0
    while (i < s.length) {
        val cp = s.codePointAt(i)
        out.add(String(Character.toChars(cp)))
        i += Character.charCount(cp)
    }
    return out
}

private fun dedup(items: List<String>, limit: Int = 50): List<String> {
    val out = ArrayList<String>(minOf(items.size, limit))
    val seen = HashSet<String>()
    for (item in items) {
        if (seen.add(item)) {
            out.add(item)
            if (out.size >= limit) break
        }
    }
    return out
}

private fun pow10(idx: Int): Int {
    var v = 1
    repeat(idx) { v *= 10 }
    return v
}

private fun cnSection(n: Int, digits: String, units: Array<String>): String {
    val out = StringBuilder()
    var zero = false
    for (idx in intArrayOf(3, 2, 1, 0)) {
        val d = (n / pow10(idx)) % 10
        if (d != 0) {
            if (zero && out.isNotEmpty()) out.append(digits[0])
            out.append(digits[d]).append(units[idx])
            zero = false
        } else if (out.isNotEmpty()) {
            zero = true
        }
    }
    return out.toString()
}

private fun cnInt(n: Long, upper: Boolean): String {
    val digits = if (upper) CN_UPPER_DIGITS else CN_DIGITS
    val units = if (upper) CN_UPPER_UNITS else CN_UNITS
    if (n == 0L) return digits[0].toString()
    val yi = (n / 100_000_000L).toInt()
    val rem = n % 100_000_000L
    val wan = (rem / 10_000L).toInt()
    val ge = (rem % 10_000L).toInt()
    val parts = StringBuilder()
    if (yi != 0) parts.append(cnSection(yi, digits, units)).append("亿")
    if (wan != 0) {
        if (parts.isNotEmpty() && wan < 1000) parts.append(digits[0])
        parts.append(cnSection(wan, digits, units)).append("万")
    }
    if (ge != 0) {
        if (parts.isNotEmpty() && ge < 1000) parts.append(digits[0])
        parts.append(cnSection(ge, digits, units))
    }
    var text = parts.toString()
    if (!upper && text.startsWith("一十")) text = text.substring(1)
    return text
}

private fun digitByDigit(body: String, digits: String): String {
    val sb = StringBuilder(body.length)
    for (c in body) sb.append(digits[c - '0'])
    return sb.toString()
}

private fun numberCandidates(body: String): List<String> {
    val n = body.toLongOrNull()
    val out = ArrayList<String>()
    if (n != null && n in 0..999_999_999_999L) {
        out.add(cnInt(n, upper = false))
        out.add(cnInt(n, upper = true))
    }
    out.add(digitByDigit(body, CN_DIGITS))
    out.add(digitByDigit(body, CN_UPPER_DIGITS))
    if (n != null && n in 1..20) {
        out.add((0x2460 + n - 1).toChar().toString())
    }
    return dedup(out)
}

private fun aliasCandidates(body: String, now: LocalDateTime): List<String> {
    val weekday = WEEKDAYS[now.dayOfWeek.value - 1].toString()
    return when (body) {
        "rq", "riqi", "date" -> listOf(
            now.format(DATE_CN),
            now.format(DATE_DASH),
            now.format(DATE_SLASH),
            "星期$weekday"
        )
        "sj", "shijian", "time" -> listOf(
            now.format(TIME_HM),
            String.format(Locale.ROOT, "%02d时%02d分", now.hour, now.minute),
            now.format(TIME_HMS)
        )
        "xq", "xingqi", "week" -> listOf("星期$weekday", "周$weekday")
        else -> emptyList()
    }
}

private fun symbolCandidates(body: String): List<String> {
    val exact = ArrayList<List<String>>()
    val prefix = ArrayList<List<String>>()
    for (group in SYMBOL_GROUPS) {
        val keys = group.pinyins + group.initials + group.keywords
        if (body in keys) {
            exact.add(group.symbols)
        } else if (keys.any { it.startsWith(body) }) {
            prefix.add(group.symbols)
        }
    }
    val out = ArrayList<String>()
    for (group in exact) out.addAll(group)
    for (group in prefix) out.addAll(group)
    return dedup(out, limit = 300)
}

/** Local candidate source for v (symbols/numbers/date-time) and u (emoji) modes. */
class VUMode(private val emojiPath: String) {
    private var emojiRows: List<EmojiRow>? = null

    fun query(preedit: String): List<String> {
        if (preedit.isEmpty()) return emptyList()
        if (preedit.startsWith("v")) return queryV(preedit.substring(1))
        if (preedit.startsWith("u")) return queryU(preedit.substring(1))
        return emptyList()
    }

    private fun queryV(body0: String): List<String> {
        if (body0.isEmpty()) return V_STARTER
        val body = body0.lowercase(Locale.ROOT)
        if (body.isNotEmpty() && body.all { it in '0'..'9' }) {
            return numberCandidates(body)
        }
        val aliases = aliasCandidates(body, LocalDateTime.now())
        val symbols = symbolCandidates(body)
        return if (aliases.isNotEmpty()) dedup(aliases + symbols) else symbols
    }

    private fun queryU(body0: String): List<String> {
        if (body0.isEmpty()) return TOP_EMOJIS
        val body = body0.lowercase(Locale.ROOT)
        val entries = loadEmoji()
        val ordered = ArrayList<String>()
        for (row in entries) if (row.pinyin == body) ordered.add(row.emoji)
        for (row in entries) if (row.pinyin != body && row.pinyin.startsWith(body)) ordered.add(row.emoji)
        for (row in entries) if (row.initials.startsWith(body)) ordered.add(row.emoji)
        for (row in entries) if (row.keyword.contains(body)) ordered.add(row.emoji)
        return dedup(ordered)
    }

    private fun loadEmoji(): List<EmojiRow> {
        emojiRows?.let { return it }
        val file = File(emojiPath)
        // Do not cache the fallback: the asset may still be extracting in the background.
        if (!file.isFile) return FALLBACK_EMOJI
        val rows = ArrayList<EmojiRow>()
        try {
            file.bufferedReader(Charsets.UTF_8).useLines { lines ->
                for (raw in lines) {
                    if (raw.isEmpty() || raw.startsWith("#")) continue
                    val parts = raw.split('\t')
                    if (parts.size < 4) continue
                    val pinyin = parts[0].trim()
                    val initials = parts[1].trim()
                    val keyword = parts[2].trim()
                    val emoji = parts[3].trim()
                    if (pinyin.isEmpty() || emoji.isEmpty()) continue
                    rows.add(
                        EmojiRow(
                            pinyin.lowercase(Locale.ROOT),
                            initials.lowercase(Locale.ROOT),
                            keyword,
                            emoji
                        )
                    )
                }
            }
        } catch (_: Exception) {
            return FALLBACK_EMOJI
        }
        emojiRows = rows
        return rows
    }
}
