#!/usr/bin/env python3
"""ObjectForest IBus engine: offline neural Chinese pinyin IME frontend.

Pure stdlib + gi.repository.IBus/GLib only (no pip dependencies).
Usage: main.py --ibus          (launched by ibus-daemon via component XML)
       main.py --xml           (print engine XML for quick testing)
"""

import json
import os
import socket
import subprocess
import sys
import time
from pathlib import Path

import gi
gi.require_version("IBus", "1.0")
from gi.repository import GLib, IBus

from vu_mode import VUMode

PROJECT_ROOT = Path(__file__).resolve().parent.parent.parent
ENGINE_NAME = "objectforest"
ENGINE_PATH = "/org/freedesktop/IBus/Engine/ObjectForest"

PAGE_SIZE = 5
TOP_K = 50
CTX_MAX = 64

PUNCT_CN = {
    ",": "，", ".": "。", "?": "？", "!": "！", ";": "；", ":": "：",
    "(": "（", ")": "）", "<": "《", ">": "》", "\\": "、",
}
NAV_KEYS = ("left", "right", "home", "end")  # clear context when not composing


def default_socket_path():
    runtime = os.environ.get("XDG_RUNTIME_DIR")
    if runtime:
        return os.path.join(runtime, "objectforest.sock")
    return "/tmp/objectforest-%d.sock" % os.getuid()


def default_model_paths():
    models = PROJECT_ROOT / "artifacts" / "models"
    paths = [str(models / "objectforest-base-q8_0.gguf"),
             str(models / "objectforest-q8_0.gguf"),
             str(models / "objectforest-smoke-q8_0.gguf")]
    env = os.environ.get("OBJECTFOREST_MODEL")
    if env:
        paths.insert(0, env)
    return paths


class DaemonClient:
    """Line-delimited JSON client for objectforest-daemon (SPEC.md section 6).
    Auto-reconnects and auto-starts the daemon when the socket is unreachable."""

    def __init__(self, socket_path=None, daemon_path=None, model_paths=None,
                 lexicon_path=None, auto_start=True, timeout=1.0):
        self.socket_path = socket_path or default_socket_path()
        self.daemon_path = daemon_path or str(PROJECT_ROOT / "engine" / "build" / "objectforest-daemon")
        self.model_paths = model_paths or default_model_paths()
        self.lexicon_path = lexicon_path or str(PROJECT_ROOT / "data" / "lexicon.tsv")
        self.auto_start = auto_start
        self.timeout = timeout
        self._sock = None
        self._req_id = 0
        self._last_start_attempt = 0.0
        self._warned_no_binary = False

    def _connect(self):
        try:
            sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            sock.settimeout(self.timeout)
            sock.connect(self.socket_path)
            self._sock = sock
            return True
        except OSError:
            self._sock = None
            return False

    def _maybe_start_daemon(self):
        if not self.auto_start:
            return
        now = time.monotonic()
        if now - self._last_start_attempt < 5.0:
            return
        self._last_start_attempt = now
        if not os.path.exists(self.daemon_path):
            if not self._warned_no_binary:
                self._warned_no_binary = True
                print("objectforest-daemon not found at %s" % self.daemon_path,
                      file=sys.stderr)
            return
        model = next((p for p in self.model_paths if os.path.exists(p)), None)
        cmd = [self.daemon_path]
        if model:
            cmd += ["--model", model]
        cmd += ["--lexicon", self.lexicon_path]
        log = open("/tmp/objectforest-daemon.log", "ab")
        subprocess.Popen(cmd, stdout=log, stderr=log, start_new_session=True)

    def _ensure_connected(self):
        if self._sock is not None:
            return True
        if not os.path.exists(self.socket_path):
            self._maybe_start_daemon()
        if self._connect():
            return True
        # stale socket or daemon still starting; spawn is throttled to 5s
        self._maybe_start_daemon()
        return self._connect()

    def _request(self, payload):
        if not self._ensure_connected():
            return None
        try:
            self._sock.sendall((json.dumps(payload) + "\n").encode())
            buf = b""
            while b"\n" not in buf:
                chunk = self._sock.recv(4096)
                if not chunk:
                    raise OSError("daemon closed connection")
                buf += chunk
            return json.loads(buf.split(b"\n", 1)[0])
        except (OSError, ValueError):
            self._close()
            return None

    def _close(self):
        if self._sock is not None:
            try:
                self._sock.close()
            except OSError:
                pass
            self._sock = None

    def ping(self):
        return self._request({"op": "ping"}) or {}

    def query(self, context, pinyin, top_k=TOP_K):
        return [t for t, _ in self.query_items(context, pinyin, top_k)]

    def query_items(self, context, pinyin, top_k=TOP_K):
        self._req_id += 1
        resp = self._request({"op": "query", "req_id": self._req_id,
                              "context": context, "pinyin": pinyin, "top_k": top_k})
        if not resp:
            return []
        out = []
        for c in resp.get("candidates", []):
            text = c.get("text", "")
            consumed = int(c.get("consumed", 0) or 0)
            out.append((text, consumed))
        return out

    def commit(self, pinyin, text):
        self._request({"op": "commit", "pinyin": pinyin, "text": text})

    def negative(self, pinyin, text):
        self._request({"op": "negative", "pinyin": pinyin, "text": text})

    def reset(self):
        self._request({"op": "reset"})


class IMEState:
    """Pure-Python pinyin IME state machine (no gi) — unit-testable without IBus.

    process_key(name, shift_held, release) returns an action tuple:
      ("commit", text)  engine must commit text and clear the UI
      ("update",)       engine must re-render preedit/lookup table
      ("consume",)      key consumed, UI unchanged
      ("pass",)         forward the key to the application
    """

    def __init__(self, client, vu_mode=None):
        self.client = client
        self.vu_mode = vu_mode or VUMode()
        self.mode = "cn"
        self.allow_surrounding = True
        self._clear()

    def reset(self):
        self._clear()
        self.client.reset()

    def _clear(self):
        self.preedit = ""
        self.candidates = []
        self.candidate_consumed = []
        self.page = 0
        self.highlighted = 0
        self.left_context = ""
        self.shift_pending = False
        self.quote_state = {}
        self._coined_pinyin = ""
        self._coined_word = ""
        self._last_commit_pinyin = ""
        self._last_commit_word = ""
        self._last_commit_ts = 0.0
        self._last_commit_neg_recorded = True

    def focus_in(self):
        self.shift_pending = False

    def focus_out(self):
        self.reset()

    def set_surrounding_text(self, text, cursor_pos):
        if not self.allow_surrounding or self.preedit or text is None:
            return
        left = text[:max(0, min(cursor_pos, len(text)))]
        left = left[max(left.rfind("\n"), left.rfind("\r")) + 1:]
        self.left_context = left[-CTX_MAX:]

    def set_content_type(self, purpose_is_sensitive):
        self.allow_surrounding = not purpose_is_sensitive
        if purpose_is_sensitive:
            self.left_context = ""

    def page_candidates(self):
        start = self.page * PAGE_SIZE
        return self.candidates[start:start + PAGE_SIZE]

    def _vu_active(self):
        return self.mode == "cn" and self.preedit[:1] in ("v", "u")

    def commit_candidate(self, global_index):
        if self.preedit and 0 <= global_index < len(self.candidates):
            return self._select_candidate(global_index)
        return ("consume",)

    def process_key(self, name, shift_held=False, release=False):
        if name in ("Shift_L", "Shift_R"):
            if not release:
                self.shift_pending = True
                return ("consume",)
            if self.shift_pending:
                self.shift_pending = False
                return self._toggle_mode()
            return ("pass",)
        if release:
            return ("pass",)
        if self.shift_pending:
            self.shift_pending = False  # another key in between: not a tap
        if name is not None and len(name) == 1 and "a" <= name <= "z":
            if self.mode == "en":
                return ("pass",)
            self.preedit += name
            self._query()
            return ("update",)
        if name is not None and len(name) == 1 and "A" <= name <= "Z":
            if self.mode == "en" or not self.preedit:
                return ("pass",)
            return self._commit_highlighted_then(name)
        if name == "'":
            if self.mode == "en":
                return ("pass",)
            if self.preedit:
                self.preedit += "'"
                self._query()
                return ("update",)
            return self._smart_quote("'")
        if name == "space":
            if self.preedit:
                return self._commit_highlighted()
            return ("pass",)
        if name is not None and name in "0123456789":
            if not self.preedit:
                return ("pass",)
            if (self._vu_active() and self.preedit.startswith("v")
                    and (self.preedit == "v" or self.preedit[1:].isdigit())):
                self.preedit += name
                self._query()
                return ("update",)
            idx = self.page * PAGE_SIZE + int(name) - 1
            if name in "12345" and idx < len(self.candidates):
                return self._select_candidate(idx)
            return ("consume",)
        if name == "return":
            if self.preedit:
                self._coined_pinyin = ""
                self._coined_word = ""
                return self._commit_text(self.preedit, learn=False)
            self.left_context = ""
            return ("pass",)
        if name == "escape":
            if self.preedit:
                if not self._vu_active():
                    self.client.reset()
                self._clear_composition()
                return ("update",)
            return ("pass",)
        if name == "backspace":
            if not self.preedit:
                self._maybe_record_negative()
                return ("pass",)
            self.preedit = self.preedit[:-1]
            if self.preedit:
                self._query()
            else:
                self._clear_composition()
            return ("update",)
        if name in ("-", "pageup"):
            if not self.preedit:
                return ("pass",)
            if self.page > 0:
                self.page -= 1
                self.highlighted = 0
            return ("update",)
        if name in ("=", "pagedown"):
            if not self.preedit:
                return ("pass",)
            if (self.page + 1) * PAGE_SIZE < len(self.candidates):
                self.page += 1
                self.highlighted = 0
            return ("update",)
        if name == "up":
            if not self.preedit:
                return ("pass",)
            if self.highlighted > 0:
                self.highlighted -= 1
            elif self.page > 0:
                self.page -= 1
                self.highlighted = len(self.page_candidates()) - 1
            return ("update",)
        if name == "down":
            if not self.preedit:
                return ("pass",)
            if self.highlighted < len(self.page_candidates()) - 1:
                self.highlighted += 1
            elif (self.page + 1) * PAGE_SIZE < len(self.candidates):
                self.page += 1
                self.highlighted = 0
            return ("update",)
        if name in NAV_KEYS:
            if not self.preedit:
                self.left_context = ""
            return ("pass",)
        if name in PUNCT_CN:
            if self.mode == "cn":
                if not self.preedit:
                    return self._commit_text(PUNCT_CN[name], learn=False)
                if not self._vu_active():
                    return self._commit_highlighted_then(PUNCT_CN[name])
            return ("pass",)
        if name == '"':
            if self.mode == "cn":
                if not self.preedit:
                    return self._smart_quote('"')
                if not self._vu_active():
                    q = self._next_quote('"')
                    return self._commit_highlighted_then(q)
            return ("pass",)
        return ("pass",)

    def _query(self):
        if self._vu_active():
            raw = self.vu_mode.query(self.preedit) or []
            items = [(t, 0) for t in raw]
        elif hasattr(self.client, "query_items"):
            items = self.client.query_items(self.left_context, self.preedit, TOP_K) or []
        else:
            raw = self.client.query(self.left_context, self.preedit, TOP_K) or []
            items = [(x[0], int(x[1])) if isinstance(x, tuple) else (x, 0) for x in raw]
        self.candidates = [t for t, _ in items]
        self.candidate_consumed = [n for _, n in items]
        self.page = 0
        self.highlighted = 0

    def _select_candidate(self, idx):
        text = self.candidates[idx]
        consumed = self.candidate_consumed[idx] if idx < len(self.candidate_consumed) else 0
        learn = not self._vu_active()
        if learn and 0 < consumed < len(self.preedit):
            seg_py = self.preedit[:consumed].replace("'", "")
            rem = self.preedit[consumed:].lstrip("'")
            if rem:
                self._coined_pinyin += seg_py
                self._coined_word += text
                self.left_context = (self.left_context + text)[-CTX_MAX:]
                self.preedit = rem
                self._query()
                return ("commit_partial", text)
        return self._commit_text(text, learn=learn)

    def _commit_highlighted(self):
        idx = self.page * PAGE_SIZE + self.highlighted
        if idx < len(self.candidates):
            return self._select_candidate(idx)
        self._coined_pinyin = ""
        self._coined_word = ""
        return self._commit_text(self.preedit, learn=False)  # daemon down: raw fallback

    def _commit_highlighted_then(self, suffix):
        idx = self.page * PAGE_SIZE + self.highlighted
        if idx < len(self.candidates):
            # If currently highlighted candidate is partial, prefer first full candidate for punct commit.
            consumed = self.candidate_consumed[idx] if idx < len(self.candidate_consumed) else 0
            if 0 < consumed < len(self.preedit):
                full_idx = next((i for i, n in enumerate(self.candidate_consumed)
                                 if n == 0 or n >= len(self.preedit)), idx)
                idx = full_idx
            word = self.candidates[idx]
            self._record_final_learn(word)
            self._remember_commit(word)
        else:
            word = self.preedit
        out = word + suffix
        self.left_context = (self.left_context + out)[-CTX_MAX:]
        self._clear_composition()
        return ("commit", out)

    def _record_final_learn(self, text):
        self.client.commit(self.preedit, text)
        if self._coined_word:
            full_py = self._coined_pinyin + self.preedit.replace("'", "")
            full_word = self._coined_word + text
            if len(full_word) >= 2 and full_py:
                self.client.commit(full_py, full_word)

    def _commit_text(self, text, *, learn):
        if learn:
            self._remember_commit(text)
            self._record_final_learn(text)
        self.left_context = (self.left_context + text)[-CTX_MAX:]
        self._clear_composition()
        return ("commit", text)

    def _remember_commit(self, word):
        if not self.preedit or not word:
            return
        self._last_commit_pinyin = self.preedit
        self._last_commit_word = word
        self._last_commit_ts = time.monotonic()
        self._last_commit_neg_recorded = False

    def _maybe_record_negative(self):
        if self._last_commit_neg_recorded or not self._last_commit_word:
            return
        if time.monotonic() - self._last_commit_ts > 5.0:
            return
        self._last_commit_neg_recorded = True
        negative = getattr(self.client, "negative", None)
        if negative is None:
            return
        try:
            negative(self._last_commit_pinyin, self._last_commit_word)
        except Exception:
            pass

    def _clear_composition(self):
        self.preedit = ""
        self.candidates = []
        self.candidate_consumed = []
        self.page = 0
        self.highlighted = 0
        self._coined_pinyin = ""
        self._coined_word = ""

    def _toggle_mode(self):
        if self.mode == "cn":
            if self.preedit:
                self.mode = "en"
                self._coined_pinyin = ""
                self._coined_word = ""
                return self._commit_text(self.preedit, learn=False)
            self.mode = "en"
        else:
            self.mode = "cn"
        return ("update",)

    def _next_quote(self, ch):
        open_ = not self.quote_state.get(ch, False)
        self.quote_state[ch] = open_
        return {"'": ("‘", "’"), '"': ("“", "”")}[ch][0 if open_ else 1]

    def _smart_quote(self, ch):
        return self._commit_text(self._next_quote(ch), learn=False)


KEYMAP = {
    IBus.KEY_space: "space",
    IBus.KEY_Return: "return",
    IBus.KEY_Escape: "escape",
    IBus.KEY_BackSpace: "backspace",
    IBus.KEY_Up: "up", IBus.KEY_Down: "down",
    IBus.KEY_Left: "left", IBus.KEY_Right: "right",
    IBus.KEY_Home: "home", IBus.KEY_End: "end",
    IBus.KEY_Page_Up: "pageup", IBus.KEY_Page_Down: "pagedown",
    IBus.KEY_Shift_L: "Shift_L", IBus.KEY_Shift_R: "Shift_R",
    IBus.KEY_minus: "-", IBus.KEY_equal: "=",
    IBus.KEY_comma: ",", IBus.KEY_period: ".", IBus.KEY_question: "?",
    IBus.KEY_exclam: "!", IBus.KEY_semicolon: ";", IBus.KEY_colon: ":",
    IBus.KEY_parenleft: "(", IBus.KEY_parenright: ")",
    IBus.KEY_less: "<", IBus.KEY_greater: ">",
    IBus.KEY_quotedbl: '"', IBus.KEY_apostrophe: "'", IBus.KEY_backslash: "\\",
}
KEYMAP.update({getattr(IBus, "KEY_%s" % c): c for c in "abcdefghijklmnopqrstuvwxyz"})
KEYMAP.update({getattr(IBus, "KEY_%s" % c): c for c in "ABCDEFGHIJKLMNOPQRSTUVWXYZ"})
KEYMAP.update({getattr(IBus, "KEY_%d" % n): str(n) for n in range(10)})


class ObjectForestEngine(IBus.Engine):
    """Thin IBus.Engine wrapper: translates key events to IMEState actions
    and renders preedit / lookup table."""

    def __init__(self, engine_name, object_path, connection):
        super().__init__(engine_name=engine_name, object_path=object_path,
                         connection=connection)
        self._state = IMEState(DaemonClient())
        self._has_surrounding_cap = False

    def _render(self):
        preedit = self._state.preedit
        if preedit:
            text = IBus.Text.new_from_string(preedit)
            text.append_attribute(IBus.AttrType.UNDERLINE,
                                  IBus.AttrUnderline.SINGLE, 0, len(preedit))
            self.update_preedit_text(text, len(preedit), True)
        else:
            self.hide_preedit_text()
        page_cands = self._state.page_candidates()
        if page_cands:
            table = IBus.LookupTable.new(PAGE_SIZE, 0, True, False)
            for cand in page_cands:
                table.append_candidate(IBus.Text.new_from_string(cand))
            table.set_cursor_pos(self._state.highlighted)
            self.update_lookup_table(table, True)
        else:
            self.hide_lookup_table()

    def _apply(self, action):
        kind = action[0]
        if kind == "commit":
            self.commit_text(IBus.Text.new_from_string(action[1]))
            self.hide_preedit_text()
            self.hide_lookup_table()
            return True
        if kind == "commit_partial":
            self.commit_text(IBus.Text.new_from_string(action[1]))
            self._render()
            return True
        if kind == "update":
            self._render()
            return True
        if kind == "consume":
            return True
        return False

    def do_process_key_event(self, keyval, keycode, state):
        if state & (IBus.ModifierType.CONTROL_MASK
                    | IBus.ModifierType.MOD1_MASK
                    | IBus.ModifierType.SUPER_MASK):
            return False
        name = KEYMAP.get(keyval)
        shift_held = bool(state & IBus.ModifierType.SHIFT_MASK)
        release = bool(state & IBus.ModifierType.RELEASE_MASK)
        return self._apply(self._state.process_key(name, shift_held=shift_held,
                                                   release=release))

    def _request_surrounding(self):
        if not self._state.allow_surrounding:
            return
        try:
            self.require_surrounding_text()
        except Exception:
            try:
                self.emit_signal(None, "org.freedesktop.IBus.Engine",
                                 "RequireSurroundingText", GLib.Variant("()", ()))
            except Exception:
                pass

    def _fetch_surrounding(self):
        if not (self._state.allow_surrounding and self._has_surrounding_cap):
            return
        try:
            text, cursor_pos, anchor_pos = self.get_surrounding_text()
        except Exception:
            return
        if text is not None:
            self.do_set_surrounding_text(text, cursor_pos, anchor_pos)

    def do_set_capabilities(self, caps):
        try:
            self._has_surrounding_cap = bool(caps & IBus.Capabilite.SURROUNDING_TEXT)
        except Exception:
            pass

    def do_set_content_type(self, purpose, hints):
        sensitive = purpose in (IBus.InputPurpose.PASSWORD, IBus.InputPurpose.PIN)
        self._state.set_content_type(sensitive)

    def do_set_surrounding_text(self, text, cursor_pos, anchor_pos):
        if text is None:
            return
        self._state.set_surrounding_text(text.get_text(), cursor_pos)

    def do_focus_in(self):
        self._state.focus_in()
        self._state.client.ping()  # warm connection / auto-start daemon
        self._request_surrounding()
        self._fetch_surrounding()

    def do_focus_out(self):
        self._state.focus_out()
        self.hide_preedit_text()
        self.hide_lookup_table()

    def do_reset(self):
        self._state.reset()
        self.hide_preedit_text()
        self.hide_lookup_table()

    def do_enable(self):
        self.do_reset()
        self._request_surrounding()

    def do_disable(self):
        self.do_reset()

    def do_page_up(self):
        self._apply(self._state.process_key("-"))

    def do_page_down(self):
        self._apply(self._state.process_key("="))

    def do_candidate_clicked(self, index, button, state):
        self._apply(self._state.commit_candidate(self._state.page * PAGE_SIZE + index))


class EngineFactory(IBus.Factory):
    def __init__(self, bus):
        super().__init__(connection=bus.get_connection(),
                         object_path=IBus.PATH_FACTORY)
        self._bus = bus
        self._engine_id = 0
        self._engines = {}
        self._warmup = DaemonClient()
        if not os.path.exists(self._warmup.socket_path):
            self._warmup._maybe_start_daemon()

    def do_create_engine(self, engine_name):
        if engine_name == ENGINE_NAME:
            self._engine_id += 1
            path = "%s/%d" % (ENGINE_PATH, self._engine_id)
            engine = ObjectForestEngine(engine_name, path,
                                        self._bus.get_connection())
            self._engines[self._engine_id] = engine
            return engine
        return super().do_create_engine(engine_name)


ENGINE_XML = """<engines>
    <engine>
        <name>objectforest</name>
        <longname>ObjectForest</longname>
        <description>Offline neural Chinese Pinyin IME (Qwen3-arch)</description>
        <language>zh</language>
        <license>MIT</license>
        <author>ObjectForest Developers</author>
        <layout>us</layout>
        <rank>1</rank>
    </engine>
</engines>
"""


def main():
    if "--xml" in sys.argv:
        print(ENGINE_XML, end="")
        return 0
    if "--ibus" not in sys.argv:
        print("usage: objectforest-engine --ibus [--xml]", file=sys.stderr)
        return 1
    IBus.init()
    bus = IBus.Bus()
    if not bus.is_connected():
        print("ibus-daemon is not running; start it with: ibus-daemon -drx",
              file=sys.stderr)
        return 1
    mainloop = GLib.MainLoop()
    bus.connect("disconnected", lambda *_: mainloop.quit())
    factory = EngineFactory(bus)  # keep strong ref to prevent GC
    bus.request_name("org.freedesktop.IBus.ObjectForest", 0)
    mainloop.run()
    return 0


if __name__ == "__main__":
    sys.exit(main())
