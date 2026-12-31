#!/usr/bin/env python3
"""Unit tests for the ObjectForest IBus frontend (pure logic, no IBus daemon).

Runs on system python3 (stdlib + unittest only):
    /usr/bin/python3 frontend/ibus/test_ibus_logic.py
"""

import json
import os
import socket
import sys
import tempfile
import threading
import unittest
from datetime import datetime

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from main import (CTX_MAX, PAGE_SIZE, TOP_K, DaemonClient, IMEState,
                  default_socket_path)
from vu_mode import VUMode


class MockClient:
    def __init__(self, candidates=None):
        self.candidates = list(candidates or [])
        self.queries = []
        self.commits = []
        self.negatives = []
        self.resets = 0

    def query(self, context, pinyin, top_k):
        self.queries.append((context, pinyin, top_k))
        return list(self.candidates)

    def commit(self, pinyin, text):
        self.commits.append((pinyin, text))

    def negative(self, pinyin, text):
        self.negatives.append((pinyin, text))

    def reset(self):
        self.resets += 1


def compose(state, text):
    for ch in text:
        action = state.process_key(ch)
        assert action[0] == "update", (ch, action)
    return state


class TestComposition(unittest.TestCase):
    def setUp(self):
        self.client = MockClient(["你好", "泥好", "你豪"])
        self.state = IMEState(self.client)

    def test_letters_append_and_query(self):
        compose(self.state, "nihao")
        self.assertEqual(self.state.preedit, "nihao")
        self.assertEqual(len(self.client.queries), 5)
        ctx, pinyin, top_k = self.client.queries[-1]
        self.assertEqual((ctx, pinyin, top_k), ("", "nihao", TOP_K))
        self.assertEqual(self.state.candidates, ["你好", "泥好", "你豪"])

    def test_apostrophe_composes(self):
        compose(self.state, "xi")
        self.state.process_key("'")
        compose(self.state, "an")
        self.assertEqual(self.state.preedit, "xi'an")
        self.assertEqual(self.client.queries[-1][1], "xi'an")

    def test_space_commits_highlighted_default(self):
        compose(self.state, "nihao")
        action = self.state.process_key("space")
        self.assertEqual(action, ("commit", "你好"))
        self.assertEqual(self.state.preedit, "")
        self.assertEqual(self.client.commits, [("nihao", "你好")])
        self.assertEqual(self.state.left_context, "你好")

    def test_space_passthrough_when_not_composing(self):
        self.assertEqual(self.state.process_key("space"), ("pass",))

    def test_digits_commit_nth_on_page(self):
        self.client.candidates = ["一", "二", "三", "四", "五", "六", "七"]
        compose(self.state, "nihao")
        self.assertEqual(self.state.process_key("2"), ("commit", "二"))
        self.assertEqual(self.state.preedit, "")

    def test_digit_out_of_range_consumed(self):
        compose(self.state, "nihao")  # 3 candidates
        self.assertEqual(self.state.process_key("5"), ("consume",))
        self.assertEqual(self.state.process_key("6"), ("consume",))
        self.assertEqual(self.state.preedit, "nihao")
        self.assertEqual(self.client.commits, [])

    def test_digit_passthrough_when_not_composing(self):
        self.assertEqual(self.state.process_key("1"), ("pass",))

    def test_enter_commits_raw_ascii(self):
        compose(self.state, "nihao")
        action = self.state.process_key("return")
        self.assertEqual(action, ("commit", "nihao"))
        self.assertEqual(self.client.commits, [])  # raw text is not learned
        self.assertEqual(self.state.left_context, "nihao")
        self.assertEqual(self.state.preedit, "")

    def test_escape_cancels_and_resets_daemon(self):
        compose(self.state, "nihao")
        self.assertEqual(self.state.process_key("escape"), ("update",))
        self.assertEqual(self.state.preedit, "")
        self.assertEqual(self.state.candidates, [])
        self.assertEqual(self.client.resets, 1)
        self.assertEqual(self.state.process_key("escape"), ("pass",))

    def test_backspace_edits_and_hides_when_empty(self):
        compose(self.state, "nihao")
        self.assertEqual(self.state.process_key("backspace"), ("update",))
        self.assertEqual(self.state.preedit, "niha")
        self.assertEqual(self.client.queries[-1][1], "niha")
        for _ in range(4):
            self.state.process_key("backspace")
        self.assertEqual(self.state.preedit, "")
        self.assertEqual(self.state.candidates, [])  # lookup hidden
        self.assertEqual(self.state.process_key("backspace"), ("pass",))

    def test_daemon_down_space_falls_back_to_raw(self):
        self.client.candidates = []
        compose(self.state, "nihao")
        self.assertEqual(self.state.process_key("space"), ("commit", "nihao"))
        self.assertEqual(self.client.commits, [])


class TestPagination(unittest.TestCase):
    def setUp(self):
        self.client = MockClient(["c%02d" % i for i in range(15)])
        self.state = IMEState(self.client)
        compose(self.state, "nihao")
        self.assertEqual(self.state.page, 0)

    def test_next_prev_pages(self):
        self.assertEqual(self.state.process_key("="), ("update",))
        self.assertEqual(self.state.page, 1)
        self.assertEqual(self.state.process_key("pagedown"), ("update",))
        self.assertEqual(self.state.page, 2)
        self.assertEqual(self.state.process_key("="), ("update",))  # clamp
        self.assertEqual(self.state.page, 2)
        self.assertEqual(self.state.process_key("-"), ("update",))
        self.assertEqual(self.state.page, 1)
        self.assertEqual(self.state.process_key("pageup"), ("update",))
        self.assertEqual(self.state.page, 0)
        self.assertEqual(self.state.process_key("-"), ("update",))  # clamp
        self.assertEqual(self.state.page, 0)

    def test_up_down_move_highlight_and_cross_pages(self):
        self.assertEqual(self.state.process_key("down"), ("update",))
        self.assertEqual(self.state.highlighted, 1)
        for _ in range(4):
            self.state.process_key("down")
        self.assertEqual((self.state.page, self.state.highlighted), (1, 0))
        self.assertEqual(self.state.process_key("up"), ("update",))
        self.assertEqual((self.state.page, self.state.highlighted), (0, 4))
        # clamp at last candidate
        self.state.page, self.state.highlighted = 2, 4
        self.assertEqual(self.state.process_key("down"), ("update",))
        self.assertEqual((self.state.page, self.state.highlighted), (2, 4))

    def test_space_commits_navigated_candidate(self):
        self.state.page, self.state.highlighted = 1, 2  # global index 7
        self.assertEqual(self.state.process_key("space"), ("commit", "c07"))
        self.assertEqual(self.client.commits, [("nihao", "c07")])

    def test_pagination_passthrough_when_not_composing(self):
        self.state.process_key("escape")
        for key in ("-", "=", "pageup", "pagedown", "up", "down"):
            self.assertEqual(self.state.process_key(key), ("pass",), key)

    def test_candidate_clicked_commits_page_index(self):
        self.state.page = 1
        action = self.state.commit_candidate(self.state.page * PAGE_SIZE + 1)
        self.assertEqual(action, ("commit", "c06"))
        self.assertEqual(self.state.process_key("1"), ("pass",))  # cleared


class TestShiftToggle(unittest.TestCase):
    def setUp(self):
        self.client = MockClient(["你好"])
        self.state = IMEState(self.client)

    def tap(self, key="Shift_L"):
        press = self.state.process_key(key)
        release = self.state.process_key(key, shift_held=True, release=True)
        return press, release

    def test_shift_tap_toggles_cn_en(self):
        self.assertEqual(self.tap()[1], ("update",))
        self.assertEqual(self.state.mode, "en")
        self.assertEqual(self.tap()[1], ("update",))
        self.assertEqual(self.state.mode, "cn")

    def test_right_shift_tap_toggles(self):
        self.tap("Shift_R")
        self.assertEqual(self.state.mode, "en")

    def test_shift_letter_does_not_toggle(self):
        self.state.process_key("Shift_L")  # press
        # shifted 'a' arrives as an unmapped keysym (name=None) in the engine
        self.assertEqual(self.state.process_key(None, shift_held=True), ("pass",))
        self.assertEqual(self.state.process_key("Shift_L", shift_held=True, release=True),
                         ("pass",))
        self.assertEqual(self.state.mode, "cn")

    def test_other_key_between_cancels_tap(self):
        self.state.process_key("Shift_L")
        self.state.process_key("a")  # another key in between
        self.assertEqual(self.state.process_key("Shift_L", shift_held=True, release=True),
                         ("pass",))
        self.assertEqual(self.state.mode, "cn")

    def test_shift_press_alone_consumed(self):
        self.assertEqual(self.state.process_key("Shift_L"), ("consume",))

    def test_toggle_while_composing_commits_raw(self):
        compose(self.state, "nihao")
        self.assertEqual(self.tap()[1], ("commit", "nihao"))
        self.assertEqual(self.state.mode, "en")
        self.assertEqual(self.state.preedit, "")
        self.assertEqual(self.client.commits, [])
        self.assertEqual(self.state.left_context, "nihao")

    def test_en_mode_letters_pass_through(self):
        self.tap()
        self.assertEqual(self.state.process_key("a"), ("pass",))
        self.assertEqual(self.state.preedit, "")
        self.assertEqual(self.state.process_key("space"), ("pass",))


class TestPunctuation(unittest.TestCase):
    def setUp(self):
        self.client = MockClient()
        self.state = IMEState(self.client)

    def test_cn_punctuation_conversion(self):
        for src, dst in {",": "，", ".": "。", "?": "？", "!": "！", ";": "；",
                         ":": "：", "(": "（", ")": "）", "<": "《", ">": "》",
                         "\\": "、"}.items():
            self.assertEqual(self.state.process_key(src), ("commit", dst), src)
        self.assertEqual(self.client.commits, [])  # punctuation is not learned
        self.assertTrue(self.state.left_context.endswith("、"))

    def test_smart_quotes_alternate(self):
        self.assertEqual(self.state.process_key('"'), ("commit", "“"))
        self.assertEqual(self.state.process_key('"'), ("commit", "”"))
        self.assertEqual(self.state.process_key('"'), ("commit", "“"))
        self.assertEqual(self.state.process_key("'"), ("commit", "‘"))
        self.assertEqual(self.state.process_key("'"), ("commit", "’"))

    def test_punctuation_passes_in_en_mode(self):
        self.state.process_key("Shift_L")
        self.state.process_key("Shift_L", shift_held=True, release=True)
        self.assertEqual(self.state.mode, "en")
        for key in (",", ".", '"', "'"):
            self.assertEqual(self.state.process_key(key), ("pass",), key)

    def test_punctuation_commits_highlighted_while_composing(self):
        self.client.candidates = ["你好", "泥好"]
        compose(self.state, "nihao")
        self.assertEqual(self.state.process_key(","), ("commit", "你好，"))
        self.assertEqual(self.state.preedit, "")
        self.assertEqual(self.client.commits, [("nihao", "你好")])
        self.assertEqual(self.state.left_context, "你好，")


class TestLeftContext(unittest.TestCase):
    def setUp(self):
        self.client = MockClient(["你好"])
        self.state = IMEState(self.client)

    def test_context_accumulates_on_commits(self):
        compose(self.state, "n")
        self.state.process_key("space")
        compose(self.state, "s")
        self.state.process_key("space")
        self.assertEqual(self.state.left_context, "你好你好")

    def test_context_capped_at_64_chars(self):
        for _ in range(3):  # 3 x 40-char raw commits
            compose(self.state, "a" * 40)
            self.state.process_key("return")
        self.assertEqual(len(self.state.left_context), CTX_MAX)
        self.assertEqual(self.state.left_context, "a" * 64)

    def test_navigation_clears_context_when_not_composing(self):
        compose(self.state, "n")
        self.state.process_key("space")
        self.assertEqual(self.state.left_context, "你好")
        for key in ("left", "right", "home", "end", "return"):
            self.assertEqual(self.state.process_key(key), ("pass",), key)
            self.assertEqual(self.state.left_context, "", key)

    def test_navigation_keeps_context_while_composing(self):
        compose(self.state, "n")
        self.state.process_key("space")
        self.assertEqual(self.state.left_context, "你好")
        compose(self.state, "h")
        for key in ("left", "right", "home", "end"):
            self.assertEqual(self.state.process_key(key), ("pass",), key)
        self.assertEqual(self.state.left_context, "你好")
        self.assertEqual(self.state.preedit, "h")

    def test_focus_out_clears_and_resets_daemon(self):
        compose(self.state, "n")
        self.state.process_key("space")
        self.state.focus_out()
        self.assertEqual(self.state.left_context, "")
        self.assertEqual(self.state.preedit, "")
        self.assertEqual(self.client.resets, 1)

    def test_reset_clears_context(self):
        compose(self.state, "n")
        self.state.process_key("space")
        self.state.reset()
        self.assertEqual(self.state.left_context, "")
        self.assertEqual(self.client.resets, 1)
        self.assertEqual(self.state.mode, "cn")  # mode survives reset


class TestSurroundingText(unittest.TestCase):
    def setUp(self):
        self.client = MockClient(["你好"])
        self.state = IMEState(self.client)

    def test_uses_only_text_left_of_cursor(self):
        self.state.set_surrounding_text("今天天气真好", 5)
        self.assertEqual(self.state.left_context, "今天天气真")

    def test_cursor_bounds_clamped(self):
        self.state.set_surrounding_text("今天", 99)
        self.assertEqual(self.state.left_context, "今天")
        self.state.set_surrounding_text("今天", -3)
        self.assertEqual(self.state.left_context, "")

    def test_current_line_only(self):
        self.state.set_surrounding_text("第一行\n第二行", 7)
        self.assertEqual(self.state.left_context, "第二行")
        self.state.set_surrounding_text("a\r\nb", 4)
        self.assertEqual(self.state.left_context, "b")

    def test_capped_at_ctx_max(self):
        self.state.set_surrounding_text("字" * 100, 100)
        self.assertEqual(len(self.state.left_context), CTX_MAX)
        self.assertEqual(self.state.left_context, "字" * CTX_MAX)

    def test_ignores_update_while_composing(self):
        compose(self.state, "h")
        self.state.set_surrounding_text("今天天气真", 5)
        self.assertEqual(self.state.left_context, "")

    def test_none_text_ignored(self):
        self.state.set_surrounding_text("今天", 2)
        self.state.set_surrounding_text(None, 0)
        self.assertEqual(self.state.left_context, "今天")

    def test_sensitive_content_type_clears_and_blocks(self):
        self.state.set_surrounding_text("secret", 6)
        self.assertEqual(self.state.left_context, "secret")
        self.state.set_content_type(True)
        self.assertFalse(self.state.allow_surrounding)
        self.assertEqual(self.state.left_context, "")
        self.state.set_surrounding_text("password", 8)
        self.assertEqual(self.state.left_context, "")
        self.state.set_content_type(False)
        self.assertTrue(self.state.allow_surrounding)
        self.state.set_surrounding_text("hello", 5)
        self.assertEqual(self.state.left_context, "hello")

    def test_surrounding_context_used_in_query(self):
        self.state.set_surrounding_text("今天天气真", 5)
        self.state.process_key("h")
        self.assertEqual(self.client.queries[-1][0], "今天天气真")

    def test_rolling_context_accumulates_after_surrounding(self):
        self.state.set_surrounding_text("今天天气真", 5)
        compose(self.state, "n")
        self.state.process_key("space")
        self.assertEqual(self.state.left_context, "今天天气真你好")


class MockDaemonServer(threading.Thread):
    """Real AF_UNIX server speaking the SPEC.md section 6 JSON line protocol."""

    def __init__(self, path):
        super().__init__(daemon=True)
        self.path = path
        self.received = []
        self.ready = threading.Event()

    def run(self):
        srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        srv.bind(self.path)
        srv.listen(1)
        self.ready.set()
        conn, _ = srv.accept()
        with conn.makefile("rwb") as f:
            while True:
                line = f.readline()
                if not line:
                    break
                req = json.loads(line)
                self.received.append(req)
                op = req["op"]
                if op == "ping":
                    resp = {"ok": True, "model_loaded": True, "lexicon_entries": 42}
                elif op == "query":
                    resp = {"req_id": req["req_id"],
                            "candidates": [{"text": "你好", "score": 0.9, "source": "lexicon"},
                                           {"text": "泥好", "score": 0.5, "source": "neural"}],
                            "latency_ms": 1.5}
                elif op in ("commit", "reset", "negative"):
                    resp = {"ok": True}
                else:
                    resp = {"ok": False}
                f.write((json.dumps(resp) + "\n").encode())
                f.flush()
        conn.close()
        srv.close()


class TestDaemonClient(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.sock_path = os.path.join(self.tmp.name, "mock.sock")
        self.server = MockDaemonServer(self.sock_path)
        self.server.start()
        self.server.ready.wait(5)
        self.client = DaemonClient(socket_path=self.sock_path, auto_start=False)

    def tearDown(self):
        self.tmp.cleanup()

    def test_ping(self):
        resp = self.client.ping()
        self.assertEqual(resp["ok"], True)
        self.assertEqual(resp["model_loaded"], True)
        self.assertEqual(resp["lexicon_entries"], 42)
        self.assertEqual(self.server.received[0]["op"], "ping")

    def test_query_returns_candidates(self):
        cands = self.client.query("今天", "nihao", 5)
        self.assertEqual(cands, ["你好", "泥好"])
        req = self.server.received[0]
        self.assertEqual(req["op"], "query")
        self.assertEqual(req["context"], "今天")
        self.assertEqual(req["pinyin"], "nihao")
        self.assertEqual(req["top_k"], 5)
        self.assertIsInstance(req["req_id"], int)

    def test_commit_and_reset(self):
        self.client.commit("nihao", "你好")
        self.client.reset()
        self.assertEqual([r["op"] for r in self.server.received], ["commit", "reset"])
        self.assertEqual(self.server.received[0]["pinyin"], "nihao")
        self.assertEqual(self.server.received[0]["text"], "你好")

    def test_negative_op(self):
        self.client.negative("nihao", "你好")
        self.assertEqual(self.server.received[0]["op"], "negative")
        self.assertEqual(self.server.received[0]["pinyin"], "nihao")
        self.assertEqual(self.server.received[0]["text"], "你好")

    def test_query_fails_gracefully_without_daemon(self):
        client = DaemonClient(socket_path=os.path.join(self.tmp.name, "missing.sock"),
                              auto_start=False)
        self.assertEqual(client.query("", "nihao", 15), [])
        self.assertEqual(client.ping(), {})

    def test_autostart_with_missing_binary_is_harmless(self):
        client = DaemonClient(socket_path=os.path.join(self.tmp.name, "missing.sock"),
                              daemon_path="/nonexistent/objectforest-daemon",
                              auto_start=True)
        self.assertEqual(client.query("", "nihao", 15), [])


class TestSocketPath(unittest.TestCase):
    def test_xdg_runtime_dir(self):
        old = os.environ.get("XDG_RUNTIME_DIR")
        os.environ["XDG_RUNTIME_DIR"] = "/run/user/test"
        try:
            self.assertEqual(default_socket_path(), "/run/user/test/objectforest.sock")
        finally:
            if old is None:
                del os.environ["XDG_RUNTIME_DIR"]
            else:
                os.environ["XDG_RUNTIME_DIR"] = old

    def test_fallback_to_tmp(self):
        old = os.environ.pop("XDG_RUNTIME_DIR", None)
        try:
            self.assertEqual(default_socket_path(),
                             "/tmp/objectforest-%d.sock" % os.getuid())
        finally:
            if old is not None:
                os.environ["XDG_RUNTIME_DIR"] = old


class TestVModeNumbers(unittest.TestCase):
    def setUp(self):
        self.vu = VUMode()

    def test_123_conversions(self):
        cands = self.vu.query("v123")
        self.assertEqual(cands[0], "一百二十三")
        self.assertIn("壹佰贰拾叁", cands)
        self.assertIn("一二三", cands)
        self.assertIn("壹贰叁", cands)

    def test_zeros_and_units(self):
        self.assertEqual(self.vu.query("v0")[0], "零")
        self.assertEqual(self.vu.query("v10")[0], "十")
        self.assertEqual(self.vu.query("v105")[0], "一百零五")
        self.assertEqual(self.vu.query("v1010")[0], "一千零一十")
        self.assertEqual(self.vu.query("v12345")[0], "一万二千三百四十五")

    def test_circled_numbers_1_to_20(self):
        self.assertIn("①", self.vu.query("v1"))
        self.assertIn("⑩", self.vu.query("v10"))
        cands = self.vu.query("v20")
        self.assertIn("⑳", cands)
        self.assertEqual(cands[-1], "⑳")
        self.assertNotIn("①", self.vu.query("v21"))


class TestVModeDateTime(unittest.TestCase):
    def setUp(self):
        self.vu = VUMode()

    def test_date_alias_vrq(self):
        before = datetime.now()
        cands = self.vu.query("vrq")
        after = datetime.now()
        self.assertIn(cands[0], {before.strftime("%Y年%m月%d日"),
                                 after.strftime("%Y年%m月%d日")})
        self.assertIn(cands[1], {before.strftime("%Y-%m-%d"),
                                 after.strftime("%Y-%m-%d")})
        self.assertIn(cands[2], {before.strftime("%Y/%m/%d"),
                                 after.strftime("%Y/%m/%d")})
        self.assertTrue(cands[3].startswith("星期"))
        self.assertEqual(len(cands[3]), 3)

    def test_time_alias_vsj(self):
        before = datetime.now()
        cands = self.vu.query("vsj")
        after = datetime.now()
        self.assertIn(cands[0], {before.strftime("%H:%M"),
                                 after.strftime("%H:%M")})
        self.assertIn(cands[1], {"%02d时%02d分" % (before.hour, before.minute),
                                 "%02d时%02d分" % (after.hour, after.minute)})
        self.assertIn(cands[2], {before.strftime("%H:%M:%S"),
                                 after.strftime("%H:%M:%S")})

    def test_week_alias_vxq(self):
        cands = self.vu.query("vxq")
        self.assertEqual(len(cands), 2)
        self.assertTrue(cands[0].startswith("星期"))
        self.assertTrue(cands[1].startswith("周"))


class TestVModeSymbols(unittest.TestCase):
    def setUp(self):
        self.vu = VUMode()

    def test_starter_menu(self):
        cands = self.vu.query("v")
        for sym in "✓×→★♥±°【】①②③":
            self.assertIn(sym, cands)

    def test_duihao_by_pinyin_and_initials(self):
        self.assertEqual(self.vu.query("vduihao")[:4], ["✓", "✔", "√", "☑"])
        self.assertEqual(self.vu.query("vdh")[:4], ["✓", "✔", "√", "☑"])

    def test_cuohao(self):
        self.assertEqual(self.vu.query("vcuohao")[:4], ["×", "✗", "✘", "☒"])
        self.assertEqual(self.vu.query("vch")[:4], ["×", "✗", "✘", "☒"])

    def test_arrows(self):
        cands = self.vu.query("vjt")
        self.assertTrue(set("→←↑↓↔⇒⇐⇔↗↘↙↖") <= set(cands))
        self.assertEqual(self.vu.query("vjiantou")[:4], ["→", "←", "↑", "↓"])

    def test_prefix_and_multiple_aliases(self):
        self.assertIn("★", self.vu.query("vxing"))
        self.assertIn("★", self.vu.query("vxingxing"))
        self.assertIn("★", self.vu.query("vxx"))
        self.assertIn("♥", self.vu.query("vxin"))
        self.assertIn("♥", self.vu.query("vax"))
        self.assertIn("±", self.vu.query("vshuxue"))
        self.assertIn("°", self.vu.query("vwendu"))
        self.assertIn("【", self.vu.query("vkuohao"))
        self.assertIn("①", self.vu.query("vxuhao"))
        self.assertIn("♪", self.vu.query("vyinyue"))
        self.assertIn("△", self.vu.query("vsanjiao"))
        self.assertIn("□", self.vu.query("vfangkuai"))
        self.assertIn("·", self.vu.query("vdian"))

    def test_chinese_keyword(self):
        self.assertIn("✓", self.vu.query("v对号"))
        self.assertIn("△", self.vu.query("v三角"))

    def test_prefix_search(self):
        # "vdui" is a prefix of "duihao"
        self.assertIn("✓", self.vu.query("vdui"))

    def test_limit_and_dedup(self):
        for query in ("v", "vx", "vd", "vsh", "vj", "vh"):
            cands = self.vu.query(query)
            self.assertLessEqual(len(cands), 50)
            self.assertEqual(len(cands), len(set(cands)))


class TestUModeEmoji(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.path = os.path.join(self.tmp.name, "emoji_pinyin.tsv")
        with open(self.path, "w", encoding="utf-8") as f:
            f.write("xiao\tx\t笑 微笑\t😂\n")
            f.write("xiao\tx\t笑 大笑\t😄\n")
            f.write("zan\tz\t赞 点赞\t👍\n")
            f.write("kaixin\tkx\t开心\t😊\n")
            f.write("xihuan\txh\t喜欢 喜爱\t😍\n")
        self.vu = VUMode(emoji_path=self.path)

    def tearDown(self):
        self.tmp.cleanup()

    def test_curated_top_emojis(self):
        cands = self.vu.query("u")
        self.assertEqual(cands[0], "😂")
        for emoji in ("😄", "😊", "🤣", "👍", "❤️", "🔥", "🎉", "😭",
                      "🙏", "🤔", "✨", "😍", "👌", "😅"):
            self.assertIn(emoji, cands)

    def test_exact_pinyin(self):
        cands = self.vu.query("uxiao")
        self.assertEqual(cands, ["😂", "😄"])
        self.assertNotIn("👍", cands)

    def test_prefix_pinyin_then_initials(self):
        cands = self.vu.query("uka")
        self.assertIn("😊", cands)
        cands = self.vu.query("uz")
        self.assertIn("👍", cands)
        cands = self.vu.query("uxh")
        self.assertIn("😍", cands)

    def test_keyword_substring(self):
        self.assertEqual(self.vu.query("u开心"), ["😊"])
        cands = self.vu.query("u微笑")
        self.assertEqual(cands, ["😂"])
        self.assertEqual(self.vu.query("u喜爱"), ["😍"])

    def test_order_and_dedup(self):
        cands = self.vu.query("ux")
        self.assertEqual(cands[:2], ["😂", "😄"])
        self.assertEqual(len(cands), len(set(cands)))
        self.assertLessEqual(len(cands), 50)

    def test_missing_file_uses_fallback(self):
        vu = VUMode(emoji_path=os.path.join(self.tmp.name, "missing.tsv"))
        self.assertIn("😂", vu.query("uxiao"))
        self.assertIn("👍", vu.query("uz"))

    def test_lazy_reload_when_path_changes(self):
        vu = VUMode(emoji_path=os.path.join(self.tmp.name, "missing.tsv"))
        self.assertIn("😂", vu.query("uxiao"))
        vu.emoji_path = self.path
        self.assertEqual(vu.query("uzan"), ["👍"])


class TestVUModeInIME(unittest.TestCase):
    def setUp(self):
        self.client = MockClient(["你好", "泥好"])
        self.tmp = tempfile.TemporaryDirectory()
        path = os.path.join(self.tmp.name, "emoji_pinyin.tsv")
        with open(path, "w", encoding="utf-8") as f:
            f.write("xiao\tx\t笑 微笑\t😂\n")
            f.write("zan\tz\t赞\t👍\n")
        self.vu = VUMode(emoji_path=path)
        self.state = IMEState(self.client, vu_mode=self.vu)

    def tearDown(self):
        self.tmp.cleanup()

    def test_v123_appends_digits_and_commits_with_space(self):
        compose(self.state, "v123")
        self.assertEqual(self.state.preedit, "v123")
        self.assertEqual(self.state.candidates[0], "一百二十三")
        self.assertIn("壹佰贰拾叁", self.state.candidates)
        self.assertIn("一二三", self.state.candidates)
        self.assertEqual(self.client.queries, [])
        action = self.state.process_key("space")
        self.assertEqual(action, ("commit", "一百二十三"))
        self.assertEqual(self.state.preedit, "")
        self.assertEqual(self.client.commits, [])
        self.assertEqual(self.client.queries, [])

    def test_vdigits_accepts_zero(self):
        compose(self.state, "v10")
        self.assertEqual(self.state.preedit, "v10")
        self.assertEqual(self.state.candidates[0], "十")

    def test_v_symbol_search_and_digit_commit_no_learn(self):
        compose(self.state, "vduihao")
        self.assertEqual(self.state.candidates[0], "✓")
        self.assertEqual(self.client.queries, [])
        action = self.state.process_key("1")
        self.assertEqual(action, ("commit", "✓"))
        self.assertEqual(self.state.preedit, "")
        self.assertEqual(self.client.commits, [])

    def test_v_date_and_time(self):
        compose(self.state, "vrq")
        self.assertTrue(self.state.candidates)
        self.state.process_key("escape")
        compose(self.state, "vsj")
        self.assertIn(":", self.state.candidates[0])
        self.assertEqual(self.client.queries, [])

    def test_u_emoji_search_and_commit_no_learn(self):
        compose(self.state, "uxiao")
        self.assertEqual(self.state.candidates, ["😂"])
        self.assertEqual(self.client.queries, [])
        action = self.state.process_key("space")
        self.assertEqual(action, ("commit", "😂"))
        self.assertEqual(self.client.commits, [])

    def test_u_mode_digit_commit_no_learn(self):
        compose(self.state, "uzan")
        self.assertEqual(self.state.candidates, ["👍"])
        self.assertEqual(self.state.process_key("1"), ("commit", "👍"))
        self.assertEqual(self.client.commits, [])

    def test_u_mode_empty_starter(self):
        compose(self.state, "u")
        self.assertEqual(self.state.candidates[0], "😂")
        self.assertEqual(self.client.queries, [])

    def test_vu_dont_trigger_mid_composition(self):
        for pinyin in ("nv", "qu", "yu"):
            self.client.queries.clear()
            state = IMEState(self.client, vu_mode=self.vu)
            compose(state, pinyin)
            self.assertEqual(state.preedit, pinyin, pinyin)
            self.assertEqual([q[1] for q in self.client.queries],
                             [pinyin[0], pinyin], pinyin)
            self.assertEqual(state.candidates, ["你好", "泥好"], pinyin)

    def test_enter_commits_raw_ascii(self):
        compose(self.state, "v123")
        action = self.state.process_key("return")
        self.assertEqual(action, ("commit", "v123"))
        self.assertEqual(self.client.commits, [])

    def test_backspace_pagination_and_escape(self):
        compose(self.state, "vduihao")
        self.assertEqual(self.state.process_key("backspace"), ("update",))
        self.assertEqual(self.state.preedit, "vduiha")
        self.state = IMEState(self.client, vu_mode=self.vu)
        compose(self.state, "v")
        self.assertEqual(self.state.process_key("="), ("update",))
        self.assertEqual(self.state.page, 1)
        self.assertEqual(self.state.process_key("-"), ("update",))
        self.assertEqual(self.state.page, 0)
        self.assertEqual(self.state.process_key("escape"), ("update",))
        self.assertEqual(self.state.preedit, "")
        self.assertEqual(self.client.resets, 0)

    def test_candidate_click_no_learn_in_vu(self):
        compose(self.state, "uxiao")
        action = self.state.commit_candidate(0)
        self.assertEqual(action, ("commit", "😂"))
        self.assertEqual(self.client.commits, [])


class TestPartialCommitAndPhraseCoining(unittest.TestCase):
    def test_partial_commit_keeps_remaining_preedit_and_coins_phrase(self):
        class DynamicClient:
            def __init__(self):
                self.queries = []
                self.commits = []

            def query_items(self, context, pinyin, top_k):
                self.queries.append((context, pinyin))
                if pinyin == "jiaonan":
                    return [("较难", 0), ("交", 4), ("叫", 4)]
                if pinyin == "nan":
                    return [("难", 0), ("男", 0)]
                return [(pinyin, 0)]

            def commit(self, pinyin, text):
                self.commits.append((pinyin, text))

            def reset(self):
                pass

        client = DynamicClient()
        state = IMEState(client)
        compose(state, "jiaonan")
        # Pick 2nd candidate "交" (consumed = 4), keeping "nan" in preedit.
        act1 = state.process_key("2")
        self.assertEqual(act1, ("commit_partial", "交"))
        self.assertEqual(state.preedit, "nan")
        self.assertEqual(state.left_context, "交")
        self.assertEqual(client.queries[-1], ("交", "nan"))
        self.assertEqual(state.candidates, ["难", "男"])

        # Pick 2nd candidate "男" (full commit) -> learns ("nan", "男") AND coined ("jiaonan", "交男").
        act2 = state.process_key("2")
        self.assertEqual(act2, ("commit", "男"))
        self.assertEqual(state.preedit, "")
        self.assertEqual(state.left_context, "交男")
        self.assertEqual(client.commits, [("nan", "男"), ("jiaonan", "交男")])

    def test_uppercase_while_composing_commits_candidate_and_letter(self):
        client = MockClient(["今天"])
        state = IMEState(client)
        compose(state, "jintian")
        self.assertEqual(state.process_key("A", shift_held=True), ("commit", "今天A"))
        self.assertEqual(state.preedit, "")
        self.assertEqual(client.commits, [("jintian", "今天")])
        self.assertEqual(state.process_key("I", shift_held=True), ("pass",))


class TestBackspaceNegativeFeedback(unittest.TestCase):
    def setUp(self):
        self.client = MockClient(["你好"])
        self.state = IMEState(self.client)

    def test_backspace_after_commit_records_negative_once(self):
        compose(self.state, "nihao")
        self.assertEqual(self.state.process_key("space"), ("commit", "你好"))
        self.assertEqual(self.state.process_key("backspace"), ("pass",))
        self.assertEqual(self.client.negatives, [("nihao", "你好")])
        self.assertEqual(self.state.process_key("backspace"), ("pass",))
        self.assertEqual(self.client.negatives, [("nihao", "你好")])

    def test_backspace_outside_window_does_not_record(self):
        compose(self.state, "nihao")
        self.state.process_key("space")
        self.state._last_commit_ts -= 6.0
        self.assertEqual(self.state.process_key("backspace"), ("pass",))
        self.assertEqual(self.client.negatives, [])

    def test_backspace_while_composing_does_not_record(self):
        compose(self.state, "nihao")
        self.state.process_key("space")
        compose(self.state, "ni")
        self.assertEqual(self.state.process_key("backspace"), ("update",))
        self.assertEqual(self.client.negatives, [])

    def test_negative_after_punctuation_commit(self):
        compose(self.state, "nihao")
        self.assertEqual(self.state.process_key("."), ("commit", "你好。"))
        self.state.process_key("backspace")
        self.assertEqual(self.client.negatives, [("nihao", "你好")])


if __name__ == "__main__":
    unittest.main(verbosity=2)
