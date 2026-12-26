#!/usr/bin/env python3
"""Microsoft Pinyin-style v mode (numbers/symbols/date-time) and u mode (emoji).

Pure stdlib only: runs on system python3 without pip dependencies.
"""

from datetime import datetime
from pathlib import Path

DEFAULT_EMOJI_PATH = (Path(__file__).resolve().parent.parent.parent
                      / "data" / "emoji_pinyin.tsv")

V_STARTER = ["✓", "×", "→", "★", "♥", "±", "°", "【", "】",
             "①", "②", "③", "日期", "时间"]

TOP_EMOJIS = ["😂", "😄", "😊", "🤣", "👍", "❤️", "🔥", "🎉", "😭",
              "🙏", "🤔", "✨", "😍", "👌", "😅"]

_WEEKDAYS = "一二三四五六日"

_CN_DIGITS = "零一二三四五六七八九"
_CN_UPPER_DIGITS = "零壹贰叁肆伍陆柒捌玖"
_CN_UNITS = ("", "十", "百", "千")
_CN_UPPER_UNITS = ("", "拾", "佰", "仟")

# (pinyin aliases, initials, Chinese keywords, symbols)
_SYMBOL_GROUPS = (
    (("duihao", "duigou"), ("dh",), ("对号", "对勾", "勾号", "正确"), "✓✔√☑"),
    (("cuohao",), ("ch",), ("错号", "叉号", "错误"), "×✗✘☒"),
    (("jiantou",), ("jt",), ("箭头", "方向"), "→←↑↓↔⇒⇐⇔↗↘↙↖"),
    (("xing", "xingxing"), ("xx",), ("星星", "星"), "★☆✦✧⭐"),
    (("xin", "aixin"), ("ax",), ("爱心", "心", "红心"), "♥❤♡💕"),
    (("shu", "shuxue"), ("sx",), ("数学", "运算"), "±×÷≠≈≤≥∞√∑∫π"),
    (("wen", "wendu"), ("wd",), ("温度", "度", "百分号"), "°℃℉‰%§※"),
    (("kuohao",), ("kh",), ("括号",), "【】《》「」『』〔〕〈〉"),
    (("xuhao",), ("xh",), ("序号", "编号"), "①②③④⑤⑥⑦⑧⑨⑩"),
    (("yinyue",), ("yy",), ("音乐", "音符"), "♩♪♫♬"),
    (("sanjiao",), ("sj",), ("三角", "三角形"), "△▲▽▼"),
    (("fangkuai",), ("fk",), ("方块", "方框"), "□■◆◇○●◎"),
    (("dian",), ("d",), ("点", "圆点"), "·•…※"),
)

_FALLBACK_EMOJI = (
    ("xiao", "x", "笑 微笑", "😂"),
    ("xiao", "x", "笑 大笑", "😄"),
    ("kaixin", "kx", "开心", "😊"),
    ("haha", "hh", "哈哈", "🤣"),
    ("zan", "z", "赞 点赞", "👍"),
    ("ai", "a", "爱 爱心", "❤️"),
    ("huo", "h", "火 热门", "🔥"),
    ("qingzhu", "qz", "庆祝", "🎉"),
    ("ku", "k", "哭", "😭"),
    ("qidao", "qd", "祈祷 拜托", "🙏"),
    ("sikao", "sk", "思考", "🤔"),
    ("shanliang", "sl", "闪亮 闪光", "✨"),
    ("xihuan", "xh", "喜欢", "😍"),
    ("hao", "h", "好的", "👌"),
    ("ganga", "gg", "尴尬", "😅"),
    ("gaoxing", "gx", "高兴", "😄"),
)


def _dedup(items, limit=50):
    out, seen = [], set()
    for item in items:
        if item not in seen:
            seen.add(item)
            out.append(item)
            if len(out) >= limit:
                break
    return out


def _cn_section(n, digits, units):
    out = []
    zero = False
    for idx in (3, 2, 1, 0):
        d = (n // (10 ** idx)) % 10
        if d:
            if zero and out:
                out.append(digits[0])
            out.append(digits[d] + units[idx])
            zero = False
        elif out:
            zero = True
    return "".join(out)


def _cn_int(n, upper=False):
    digits = _CN_UPPER_DIGITS if upper else _CN_DIGITS
    units = _CN_UPPER_UNITS if upper else _CN_UNITS
    if n == 0:
        return digits[0]
    # shortcut: values >= 10**12 (beyond 亿) are out of scope for IME input
    yi, rem = divmod(n, 10 ** 8)
    wan, ge = divmod(rem, 10 ** 4)
    parts = []
    if yi:
        parts.append(_cn_section(yi, digits, units) + "亿")
    if wan:
        if parts and wan < 1000:
            parts.append(digits[0])
        parts.append(_cn_section(wan, digits, units) + "万")
    if ge:
        if parts and ge < 1000:
            parts.append(digits[0])
        parts.append(_cn_section(ge, digits, units))
    text = "".join(parts)
    if not upper and text.startswith("一十"):
        text = text[1:]
    return text


def _number_candidates(body):
    n = int(body)
    out = [
        _cn_int(n, upper=False),
        _cn_int(n, upper=True),
        "".join(_CN_DIGITS[int(c)] for c in body),
        "".join(_CN_UPPER_DIGITS[int(c)] for c in body),
    ]
    if 1 <= n <= 20:
        out.append(chr(0x2460 + n - 1))
    return _dedup(out)


def _alias_candidates(body):
    now = datetime.now()
    weekday = _WEEKDAYS[now.weekday()]
    if body in ("rq", "riqi", "date"):
        return [now.strftime("%Y年%m月%d日"),
                now.strftime("%Y-%m-%d"),
                now.strftime("%Y/%m/%d"),
                "星期" + weekday]
    if body in ("sj", "shijian", "time"):
        return [now.strftime("%H:%M"),
                "%02d时%02d分" % (now.hour, now.minute),
                now.strftime("%H:%M:%S")]
    if body in ("xq", "xingqi", "week"):
        return ["星期" + weekday, "周" + weekday]
    return []


def _symbol_candidates(body):
    exact, prefix = [], []
    for pinyins, initials, keywords, symbols in _SYMBOL_GROUPS:
        keys = pinyins + initials + keywords
        if body in keys:
            exact.append(symbols)
        elif any(key.startswith(body) for key in keys):
            prefix.append(symbols)
    out = []
    for group in exact + prefix:
        out.extend(group)
    return _dedup(out)


class VUMode:
    """Local candidate source for v (symbols/numbers/date-time) and u (emoji)."""

    def __init__(self, emoji_path=None):
        self.emoji_path = (Path(emoji_path) if emoji_path is not None
                           else DEFAULT_EMOJI_PATH)
        self._emoji = None
        self._emoji_source = None

    def query(self, preedit):
        if not preedit:
            return []
        if preedit.startswith("v"):
            return self._query_v(preedit[1:])
        if preedit.startswith("u"):
            return self._query_u(preedit[1:])
        return []

    def _query_v(self, body):
        if not body:
            return list(V_STARTER)
        body = body.lower()
        if body.isdigit():
            return _number_candidates(body)
        aliases = _alias_candidates(body)
        symbols = _symbol_candidates(body)
        if aliases:
            return _dedup(aliases + symbols)
        return symbols

    def _query_u(self, body):
        if not body:
            return list(TOP_EMOJIS)
        body = body.lower()
        entries = self._load_emoji()
        tiers = (
            [row for row in entries if row[0] == body],
            [row for row in entries
             if row[0] != body and row[0].startswith(body)],
            [row for row in entries if row[1].startswith(body)],
            [row for row in entries if body in row[2]],
        )
        ordered = []
        for tier in tiers:
            ordered.extend(row[3] for row in tier)
        return _dedup(ordered)

    def _load_emoji(self):
        source = str(self.emoji_path)
        if self._emoji is not None and self._emoji_source == source:
            return self._emoji
        rows = []
        try:
            with open(self.emoji_path, "r", encoding="utf-8") as f:
                for line in f:
                    line = line.rstrip("\n")
                    if not line or line.startswith("#"):
                        continue
                    parts = line.split("\t")
                    if len(parts) < 4:
                        continue
                    pinyin, initials, keyword, emoji = (p.strip()
                                                        for p in parts[:4])
                    if not pinyin or not emoji:
                        continue
                    rows.append((pinyin.lower(), initials.lower(), keyword,
                                 emoji))
        except OSError:
            rows = list(_FALLBACK_EMOJI)
        self._emoji = rows
        self._emoji_source = source
        return rows
