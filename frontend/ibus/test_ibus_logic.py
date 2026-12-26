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

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from main import (CTX_MAX, PAGE_SIZE, TOP_K, DaemonClient, IMEState,
                  default_socket_path)


class MockClient:
    def __init__(self, candidates=None):
        self.candidates = list(candidates or [])
        self.queries = []
        self.commits = []
        self.resets = 0

    def query(self, context, pinyin, top_k):
        self.queries.append((context, pinyin, top_k))
        return list(self.candidates)

    def commit(self, pinyin, text):
        self.commits.append((pinyin, text))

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
                         ":": "：", "(": "（", ")": "）", "<": "《", ">": "》"}.items():
            self.assertEqual(self.state.process_key(src), ("commit", dst), src)
        self.assertEqual(self.client.commits, [])  # punctuation is not learned
        self.assertTrue(self.state.left_context.endswith("》"))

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

    def test_punctuation_passes_while_composing(self):
        compose(self.state, "ni")
        self.assertEqual(self.state.process_key(","), ("pass",))
        self.assertEqual(self.state.preedit, "ni")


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
                elif op in ("commit", "reset"):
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


if __name__ == "__main__":
    unittest.main(verbosity=2)
